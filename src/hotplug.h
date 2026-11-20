/* hotplug.h - physical device hotplug notifications. Public interface only.
 * Implemented in M2: udev monitor when built with libudev, otherwise an
 * inotify watch of the /dev/input directory (docs/ARCHITECTURE.md §8.5). */
#ifndef VPAD_HOTPLUG_H
#define VPAD_HOTPLUG_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>

/* Backend in use. */
enum hotplug_backend {
    HOTPLUG_BACKEND_NONE = 0,
    HOTPLUG_BACKEND_UDEV,
    HOTPLUG_BACKEND_INOTIFY,
};

enum hotplug_action {
    HOTPLUG_IGNORED = 0,
    HOTPLUG_ADD,
    HOTPLUG_REMOVE,
};

#define HOTPLUG_PENDING_MAX 16u

struct hotplug_event {
    enum hotplug_action action;
    char path[PATH_MAX];                   /* e.g. /dev/input/event5 */
};

struct hotplug {
    int fd;                                /* monitor fd, -1 when inactive */
    enum hotplug_backend backend;
    int wd;                                /* inotify watch descriptor */
    char watch_dir[PATH_MAX];              /* inotify: watched directory */
    void *udev;                            /* struct udev * (udev backend) */
    void *monitor;                         /* struct udev_monitor * */
    struct hotplug_event pending[HOTPLUG_PENDING_MAX];
    unsigned int head;
    unsigned int count;
};

/* Initializes hotplug. With libudev built in, prefers a kernel udev
 * monitor filtered to the input subsystem; on failure (or without
 * libudev) falls back to inotify on watch_dir (NULL = /dev/input).
 * Returns 0 or a negative errno. */
int hotplug_init(struct hotplug *hp, const char *watch_dir);

/* Forces the inotify backend on watch_dir (deterministic test seam).
 * Returns 0 or a negative errno. */
int hotplug_init_inotify(struct hotplug *hp, const char *watch_dir);

/* Human-readable backend name ("udev", "inotify", "none"). */
const char *hotplug_backend_name(const struct hotplug *hp);

/* The fd to register with epoll (readable when events are pending).
 * Returns -1 when inactive. */
int hotplug_fd(const struct hotplug *hp);

/* Pops one decoded add/remove event for an input event device node.
 * Non-device notifications are filtered out internally. Returns 0 and
 * fills action/path, or -EAGAIN when nothing is pending, or a negative
 * errno. */
int hotplug_next(struct hotplug *hp, struct hotplug_event *out);

/* Closes the monitor and all descriptors. Safe on uninitialized state. */
void hotplug_shutdown(struct hotplug *hp);

#endif /* VPAD_HOTPLUG_H */
