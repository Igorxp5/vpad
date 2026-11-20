/* test_slot.c - slot manager (M1): pad creation in slot order, identity
 * composition, neutral emission and rollback on partial creation failure.
 * Uses a deterministic fake sink backend (no syscalls). The real-uinput
 * variant skips (exit 77) when /dev/uinput is not usable. */
#include "slot.h"
#include "sink_uinput.h"
#include "test.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>

/* --- fake backend bookkeeping ----------------------------------------------- */

#define FAKE_MAX 8u

struct fake_pad {
    struct sink base;
    char name[64];
    struct gamepad_state last_state;   /* last state emitted to this pad */
    unsigned emit_count;
};

struct fake_record {
    char name[64];
    struct sink_config cfg;
    bool destroyed;
};

static struct fake_record f_rec[FAKE_MAX];
static unsigned f_n;
static unsigned f_create_calls;
static unsigned f_emit_calls;
static int f_fail_at;                    /* 0 = never; N = Nth create fails */
static char f_node_seen[256];

static void fake_reset(void)
{
    memset(f_rec, 0, sizeof(f_rec));
    f_n = 0u;
    f_create_calls = 0u;
    f_emit_calls = 0u;
    f_fail_at = 0;
    f_node_seen[0] = '\0';
}

static int fake_create(struct sink *snk, const struct sink_config *cfg)
{
    f_create_calls++;
    if (f_fail_at != 0 && f_create_calls == (unsigned)f_fail_at) {
        return -EIO;
    }
    struct fake_pad *fp = (struct fake_pad *)snk;
    snprintf(fp->name, sizeof(fp->name), "%s", cfg->name);
    if (f_n < FAKE_MAX) {
        f_rec[f_n].cfg = *cfg;
        snprintf(f_rec[f_n].name, sizeof(f_rec[f_n].name), "%s", cfg->name);
        f_n++;
    }
    if (cfg->device_node != NULL) {
        snprintf(f_node_seen, sizeof(f_node_seen), "%s", cfg->device_node);
    }
    return 0;
}

static int fake_emit(struct sink *snk, const struct gamepad_state *state)
{
    struct fake_pad *fp = (struct fake_pad *)snk;
    fp->last_state = *state;
    fp->emit_count++;
    f_emit_calls++;
    return 0;
}

static void fake_destroy(struct sink *snk)
{
    struct fake_pad *fp = (struct fake_pad *)snk;
    for (unsigned i = 0; i < f_n; i++) {
        if (!f_rec[i].destroyed && strcmp(f_rec[i].name, fp->name) == 0) {
            f_rec[i].destroyed = true;
            break;
        }
    }
}

static const struct sink_ops fake_ops = {
    .create = fake_create,
    .emit = fake_emit,
    .handle_ff = NULL,
    .destroy = fake_destroy,
};

static const struct sink_backend fake_backend = {
    .ops = &fake_ops,
    .object_size = sizeof(struct fake_pad),
};

/* --- tests ------------------------------------------------------------------- */

static int test_slot_create_in_order(void)
{
    fake_reset();
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    cfg.slots = 3u;

    struct slot_manager sm;
    EXPECT_EQ_INT(slot_manager_init_backend(&sm, &cfg, &fake_backend, NULL), 0);
    EXPECT_EQ_INT(sm.n_slots, 3u);
    EXPECT_EQ_INT(f_create_calls, 3u);
    for (uint32_t i = 0; i < 3u; i++) {
        EXPECT(sm.slots[i].pad != NULL);
        EXPECT(sm.slots[i].bound == NULL);
        EXPECT_EQ_INT(sm.slots[i].cfg.index, (int)(i + 1u));
    }

    /* Identity per docs/ARCHITECTURE.md §5.1. */
    static const char *want_names[] = { "v-pad Slot 1", "v-pad Slot 2",
                                        "v-pad Slot 3" };
    static const char *want_phys[] = { "vpad/slot1", "vpad/slot2",
                                       "vpad/slot3" };
    for (unsigned i = 0; i < 3u; i++) {
        EXPECT_EQ_INT(strcmp(f_rec[i].name, want_names[i]), 0);
        EXPECT_EQ_INT(strcmp(f_rec[i].cfg.name, want_names[i]), 0);
        EXPECT_EQ_INT(strcmp(f_rec[i].cfg.phys, want_phys[i]), 0);
        EXPECT_EQ_INT(f_rec[i].cfg.vendor, 0x045e);
        EXPECT_EQ_INT(f_rec[i].cfg.product, 0x028e);
        EXPECT_EQ_INT(f_rec[i].cfg.version, 0x0114 + (int)i);
        EXPECT(!f_rec[i].destroyed);
    }

    /* Neutral startup report reaches every pad. */
    EXPECT_EQ_INT(slot_manager_emit_neutral(&sm), 0);
    EXPECT_EQ_INT(f_emit_calls, 3u);

    /* Shutdown destroys every pad (reverse order) and clears pointers. */
    slot_manager_shutdown(&sm);
    EXPECT_EQ_INT(sm.n_slots, 0u);
    for (unsigned i = 0; i < 3u; i++) {
        EXPECT(sm.slots[i].pad == NULL);
        EXPECT(f_rec[i].destroyed);
    }
    return 0;
}

static int test_slot_partial_failure_rolls_back(void)
{
    fake_reset();
    f_fail_at = 2;                       /* second create fails */
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    cfg.slots = 3u;

    struct slot_manager sm;
    int rc = slot_manager_init_backend(&sm, &cfg, &fake_backend, "/alt/node");
    EXPECT_EQ_INT(rc, -EIO);
    /* Creation stops at the first failure: calls 1 and 2 ran. */
    EXPECT_EQ_INT(f_create_calls, 2u);

    /* Slot 1 was created and must have been destroyed again; slots 2..3
     * stay empty and no pad pointer leaks. */
    EXPECT_EQ_INT(sm.n_slots, 0u);
    for (uint32_t i = 0; i < VPAD_MAX_SLOTS; i++) {
        EXPECT(sm.slots[i].pad == NULL);
    }
    EXPECT_EQ_INT(f_n, 1u);
    EXPECT(f_rec[0].destroyed);
    EXPECT_EQ_INT(strcmp(f_node_seen, "/alt/node"), 0);
    return 0;
}

static int test_slot_rejects_bad_arguments(void)
{
    fake_reset();
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    struct slot_manager sm;

    EXPECT_EQ_INT(slot_manager_init_backend(NULL, &cfg, &fake_backend, NULL),
                  -EINVAL);
    EXPECT_EQ_INT(slot_manager_init_backend(&sm, NULL, &fake_backend, NULL),
                  -EINVAL);
    EXPECT_EQ_INT(slot_manager_init_backend(&sm, &cfg, NULL, NULL), -EINVAL);

    struct sink_backend no_ops = { NULL, sizeof(struct fake_pad) };
    EXPECT_EQ_INT(slot_manager_init_backend(&sm, &cfg, &no_ops, NULL), -EINVAL);

    struct sink_backend tiny = { &fake_ops, sizeof(struct sink) - 1u };
    EXPECT_EQ_INT(slot_manager_init_backend(&sm, &cfg, &tiny, NULL), -EINVAL);

    struct vpad_config zero_slots;
    config_set_defaults(&zero_slots);
    zero_slots.slots = 0u;
    EXPECT_EQ_INT(slot_manager_init_backend(&sm, &zero_slots, &fake_backend,
                                            NULL),
                  -EINVAL);
    return 0;
}

/* --- M2 binding: first-free, bind, unbind (neutral emit) --------------------- */

static int test_slot_first_free_and_bind(void)
{
    fake_reset();
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    cfg.slots = 2u;

    struct slot_manager sm;
    EXPECT_EQ_INT(slot_manager_init_backend(&sm, &cfg, &fake_backend, NULL), 0);

    uint32_t idx = 0;
    EXPECT_EQ_INT(slot_first_free(&sm, &idx), 0);
    EXPECT_EQ_INT(idx, 1u);

    struct source src1;
    struct source src2;
    memset(&src1, 0, sizeof(src1));
    memset(&src2, 0, sizeof(src2));
    snprintf(src1.name, sizeof(src1.name), "src1");
    snprintf(src2.name, sizeof(src2.name), "src2");

    EXPECT_EQ_INT(slot_bind(&sm, 1u, &src1), 0);
    EXPECT(sm.slots[0].bound == &src1);
    EXPECT_EQ_INT(slot_bind(&sm, 1u, &src2), -EBUSY);
    EXPECT_EQ_INT(slot_first_free(&sm, &idx), 0);
    EXPECT_EQ_INT(idx, 2u);

    /* Invalid indices. */
    EXPECT_EQ_INT(slot_bind(&sm, 0u, &src2), -EINVAL);
    EXPECT_EQ_INT(slot_bind(&sm, 3u, &src2), -EINVAL);
    EXPECT_EQ_INT(slot_bind(&sm, 1u, NULL), -EINVAL);

    /* Slot lookup by source. */
    EXPECT_EQ_INT(slot_find_by_source(&sm, &src1), 0);
    EXPECT_EQ_INT(slot_find_by_source(&sm, &src2), -1);

    /* Unbind emits the neutral state to the pad and clears the binding. */
    unsigned before = ((struct fake_pad *)sm.slots[0].pad)->emit_count;
    EXPECT_EQ_INT(slot_unbind(&sm, 1u), 0);
    EXPECT(sm.slots[0].bound == NULL);
    struct fake_pad *pad0 = (struct fake_pad *)sm.slots[0].pad;
    EXPECT_EQ_INT(pad0->emit_count, before + 1u);
    EXPECT_EQ_INT(pad0->last_state.buttons, 0u);
    EXPECT_EQ_INT(pad0->last_state.lx, 0);
    EXPECT_EQ_INT(slot_unbind(&sm, 1u), -ENOENT);       /* already free */
    EXPECT_EQ_INT(slot_unbind(&sm, 0u), -EINVAL);
    EXPECT_EQ_INT(slot_unbind(&sm, 9u), -EINVAL);
    EXPECT_EQ_INT(slot_find_by_source(&sm, &src1), -1);

    /* Exhaustion. */
    EXPECT_EQ_INT(slot_bind(&sm, 1u, &src1), 0);
    EXPECT_EQ_INT(slot_bind(&sm, 2u, &src2), 0);
    EXPECT_EQ_INT(slot_first_free(&sm, &idx), -ENOSPC);

    EXPECT_EQ_INT(slot_first_free(NULL, &idx), -EINVAL);
    EXPECT_EQ_INT(slot_first_free(&sm, NULL), -EINVAL);

    slot_manager_shutdown(&sm);
    return 0;
}

static int test_slot_emit_state(void)
{
    fake_reset();
    struct vpad_config cfg;
    config_set_defaults(&cfg);

    struct slot_manager sm;
    EXPECT_EQ_INT(slot_manager_init_backend(&sm, &cfg, &fake_backend, NULL), 0);

    struct gamepad_state st;
    gamepad_state_neutral(&st);
    st.buttons = 1u << VPAD_BTN_EAST;
    st.lx = -1234;
    EXPECT_EQ_INT(slot_emit_state(&sm, 1u, &st), 0);
    struct fake_pad *pad0 = (struct fake_pad *)sm.slots[0].pad;
    EXPECT_EQ_INT(pad0->last_state.buttons, 1u << VPAD_BTN_EAST);
    EXPECT_EQ_INT(pad0->last_state.lx, -1234);
    EXPECT_EQ_INT(slot_emit_state(&sm, 2u, &st), -EINVAL);
    EXPECT_EQ_INT(slot_emit_state(&sm, 1u, NULL), -EINVAL);

    slot_manager_shutdown(&sm);
    return 0;
}

static int test_slot_real_uinput_wrapper(void)
{
    int probe_fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (probe_fd < 0) {
        SKIP("cannot open /dev/uinput (missing module or no permission)");
    }
    close(probe_fd);

    struct vpad_config cfg;
    config_set_defaults(&cfg);
    struct slot_manager sm;
    EXPECT_EQ_INT(slot_manager_init(&sm, &cfg), 0);
    EXPECT_EQ_INT(sm.n_slots, 1u);
    EXPECT_EQ_INT(slot_manager_emit_neutral(&sm), 0);
    slot_manager_shutdown(&sm);
    return 0;
}

void suite_slot(void)
{
    RUN(test_slot_create_in_order);
    RUN(test_slot_partial_failure_rolls_back);
    RUN(test_slot_rejects_bad_arguments);
    RUN(test_slot_first_free_and_bind);
    RUN(test_slot_emit_state);
    RUN(test_slot_real_uinput_wrapper);
}
