/* test_hotplug.c - hotplug module: inotify backend over a temp dir,
 * event decoding and filtering, queue behavior and shutdown. Deterministic:
 * the inotify backend is forced explicitly, so the test does not depend on
 * udev or on the host's /dev/input contents. */
#include "physical/hotplug.h"
#include "test.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* --- temp dir fixture ---------------------------------------------------- */

static char t_base[64] = "";

static int ensure_base(void)
{
    if (t_base[0] != '\0') {
        return 0;
    }
    char tmpl[] = "/tmp/opencode/vpad-hp-XXXXXX";
    if (access("/tmp/opencode", X_OK) != 0) {
        strcpy(tmpl, "/tmp/vpad-hp-XXXXXX");
    }
    if (mkdtemp(tmpl) == NULL) {
        return -1;
    }
    snprintf(t_base, sizeof(t_base), "%s", tmpl);
    return 0;
}

/* --- tests ---------------------------------------------------------------- */

static int test_hotplug_init_errors(void)
{
    struct hotplug hp;
    memset(&hp, 0, sizeof(hp));

    EXPECT_EQ_INT(hotplug_init(NULL, NULL), -EINVAL);
    EXPECT_EQ_INT(hotplug_next(NULL, NULL), -EINVAL);

    /* Watching a nonexistent directory must fail with a clear errno. */
    EXPECT_EQ_INT(hotplug_init_inotify(&hp, "/nonexistent-vpad-dir"), -ENOENT);
    EXPECT_EQ_INT(hp.fd, -1);
    EXPECT_EQ_INT(hotplug_fd(&hp), -1);
    EXPECT(strcmp(hotplug_backend_name(&hp), "none") == 0);

    /* Shutdown on an inactive object is a no-op. */
    hotplug_shutdown(&hp);
    return 0;
}

static int test_hotplug_inotify_add_remove(void)
{
    if (ensure_base() != 0) {
        SKIP("cannot create temp dir");
    }
    struct hotplug hp;
    int rc = hotplug_init_inotify(&hp, t_base);
    if (rc != 0) {
        SKIP("inotify is not available on this system");
    }
    EXPECT(strcmp(hotplug_backend_name(&hp), "inotify") == 0);
    EXPECT(hotplug_fd(&hp) >= 0);

    /* Nothing pending initially. */
    struct hotplug_event ev;
    EXPECT_EQ_INT(hotplug_next(&hp, &ev), -EAGAIN);

    /* Creating a matching node produces an ADD with the full path. */
    char node[512];
    snprintf(node, sizeof(node), "%s/event99", t_base);
    FILE *f = fopen(node, "w");
    if (f == NULL) {
        hotplug_shutdown(&hp);
        SKIP("cannot create a watch file in the temp dir");
    }
    fclose(f);

    rc = hotplug_next(&hp, &ev);
    EXPECT_EQ_INT(rc, 0);
    EXPECT_EQ_INT(ev.action, HOTPLUG_ADD);
    EXPECT(strcmp(ev.path, node) == 0);

    /* Non-device names are filtered out (js*, by-id symlinks, temp). */
    char other[512];
    snprintf(other, sizeof(other), "%s/js7", t_base);
    f = fopen(other, "w");
    EXPECT(f != NULL);
    fclose(f);
    snprintf(other, sizeof(other), "%s/.tmp-unlink", t_base);
    f = fopen(other, "w");
    EXPECT(f != NULL);
    fclose(f);

    /* Deleting the event node produces a REMOVE. */
    EXPECT_EQ_INT(unlink(node), 0);
    rc = hotplug_next(&hp, &ev);
    EXPECT_EQ_INT(rc, 0);
    EXPECT_EQ_INT(ev.action, HOTPLUG_REMOVE);
    EXPECT(strcmp(ev.path, node) == 0);
    /* The filtered js7/.tmp-unlink notifications must not surface. */
    EXPECT_EQ_INT(hotplug_next(&hp, &ev), -EAGAIN);

    hotplug_shutdown(&hp);
    EXPECT_EQ_INT(hp.fd, -1);
    EXPECT_EQ_INT(hp.wd, -1);
    EXPECT_EQ_INT(hotplug_fd(&hp), -1);
    (void)unlink(other);
    return 0;
}

static int test_hotplug_queue_drain_batch(void)
{
    if (ensure_base() != 0) {
        SKIP("cannot create temp dir");
    }
    struct hotplug hp;
    int rc = hotplug_init_inotify(&hp, t_base);
    if (rc != 0) {
        SKIP("inotify is not available on this system");
    }

    /* Create several nodes at once: one drain pass must enqueue them all
     * in order, and hotplug_next must pop them from the queue before
     * reading the fd again. */
    for (int i = 0; i < 4; i++) {
        char node[512];
        snprintf(node, sizeof(node), "%s/event1%d", t_base, i);
        FILE *f = fopen(node, "w");
        if (f == NULL) {
            hotplug_shutdown(&hp);
            SKIP("cannot create watch files");
        }
        fclose(f);
    }

    int seen = 0;
    struct hotplug_event ev;
    while ((rc = hotplug_next(&hp, &ev)) == 0) {
        EXPECT_EQ_INT(ev.action, HOTPLUG_ADD);
        EXPECT(strstr(ev.path, "/event1") != NULL);
        char node[512];
        snprintf(node, sizeof(node), "%s/event1%d", t_base, seen);
        EXPECT(strcmp(ev.path, node) == 0);
        seen++;
    }
    EXPECT_EQ_INT(rc, -EAGAIN);
    EXPECT_EQ_INT(seen, 4);

    /* Unlink only after the queue drained: deleting during the loop
     * would enqueue fresh REMOVE events. */
    for (int i = 0; i < 4; i++) {
        char node[512];
        snprintf(node, sizeof(node), "%s/event1%d", t_base, i);
        (void)unlink(node);
    }

    hotplug_shutdown(&hp);
    return 0;
}

void suite_hotplug(void)
{
    RUN(test_hotplug_init_errors);
    RUN(test_hotplug_inotify_add_remove);
    RUN(test_hotplug_queue_drain_batch);
}
