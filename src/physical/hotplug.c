/* hotplug.c - hotplug notifications.
 *
 * udev monitor (when built with libudev, -DVPAD_HAVE_UDEV) filtered to
 * the input subsystem; inotify on the /dev/input device directory as the
 * always-available fallback. Both backends decode to add/remove events
 * for /dev/input/event* nodes; everything else (by-id/by-path symlinks,
 * js/mouse nodes, other subsystems) is filtered out.
 */
#include "physical/hotplug.h"
#include "core/log.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <sys/inotify.h>

#ifdef VPAD_HAVE_UDEV
#include <libudev.h>
#endif

#define HOTPLUG_DEFAULT_DIR "/dev/input"
#define EVENT_NODE_PREFIX "event"

const char *hotplug_backend_name(const struct hotplug *hp)
{
    if (hp == NULL) {
        return "none";
    }
    switch (hp->backend) {
    case HOTPLUG_BACKEND_UDEV:    return "udev";
    case HOTPLUG_BACKEND_INOTIFY: return "inotify";
    case HOTPLUG_BACKEND_NONE:
    default:
        return "none";
    }
}

int hotplug_fd(const struct hotplug *hp)
{
    return (hp != NULL) ? hp->fd : -1;
}

static void hotplug_enqueue(struct hotplug *hp, enum hotplug_action action,
                            const char *path)
{
    if (hp->count >= HOTPLUG_PENDING_MAX) {
        log_warn("hotplug queue full: dropping %s event for '%s'",
                 (action == HOTPLUG_ADD) ? "add" : "remove", path);
        return;
    }
    unsigned int tail = (hp->head + hp->count) % HOTPLUG_PENDING_MAX;
    hp->pending[tail].action = action;
    snprintf(hp->pending[tail].path, sizeof(hp->pending[tail].path), "%s",
             path);
    hp->count++;
}

/* --- inotify backend --------------------------------------------------------- */

int hotplug_init_inotify(struct hotplug *hp, const char *watch_dir)
{
    if (hp == NULL) {
        return -EINVAL;
    }
    /* Leave the object in a defined inactive state first so a failed
     * init never reports a stale fd. */
    hp->fd = -1;
    hp->wd = -1;
    hp->backend = HOTPLUG_BACKEND_NONE;
    hp->udev = NULL;
    hp->monitor = NULL;
    hp->head = 0u;
    hp->count = 0u;

    const char *dir = (watch_dir != NULL && watch_dir[0] != '\0')
        ? watch_dir
        : HOTPLUG_DEFAULT_DIR;

    int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (fd < 0) {
        int err = errno;
        log_error("inotify_init1 failed: %s", strerror(err));
        return -err;
    }
    uint32_t mask = IN_CREATE | IN_DELETE | IN_MOVED_TO | IN_MOVED_FROM;
    int wd = inotify_add_watch(fd, dir, mask);
    if (wd < 0) {
        int err = errno;
        log_error("watching '%s' for hotplug failed: %s", dir, strerror(err));
        close(fd);
        return -err;
    }

    hp->fd = fd;
    hp->wd = wd;
    hp->backend = HOTPLUG_BACKEND_INOTIFY;
    snprintf(hp->watch_dir, sizeof(hp->watch_dir), "%s", dir);
    hp->udev = NULL;
    hp->monitor = NULL;
    hp->head = 0u;
    hp->count = 0u;
    log_info("hotplug backend: inotify on '%s'", dir);
    return 0;
}

static int inotify_drain(struct hotplug *hp)
{
    /* Fixed buffer, no heap. One drain pass decodes all queued records. */
    unsigned char buf[4096]
        __attribute__((aligned(__alignof__(struct inotify_event))));
    ssize_t len = read(hp->fd, buf, sizeof(buf));
    if (len < 0) {
        int err = errno;
        return (err == EAGAIN || err == EWOULDBLOCK) ? -EAGAIN : -err;
    }

    for (ssize_t off = 0; off + (ssize_t)sizeof(struct inotify_event) <= len;) {
        const struct inotify_event *ie =
            (const struct inotify_event *)(void *)(buf + off);
        off += (ssize_t)(sizeof(struct inotify_event) + ie->len);

        if ((ie->mask & IN_ISDIR) != 0 || ie->len == 0u) {
            continue;
        }
        if (strncmp(ie->name, EVENT_NODE_PREFIX,
                    strlen(EVENT_NODE_PREFIX)) != 0) {
            continue;                        /* js*, mice*, temp files */
        }

        enum hotplug_action action = HOTPLUG_IGNORED;
        if ((ie->mask & (IN_CREATE | IN_MOVED_TO)) != 0) {
            action = HOTPLUG_ADD;
        } else if ((ie->mask & (IN_DELETE | IN_MOVED_FROM)) != 0) {
            action = HOTPLUG_REMOVE;
        }
        if (action == HOTPLUG_IGNORED) {
            continue;
        }

        char path[PATH_MAX];
        snprintf(path, sizeof(path), "%.1024s/%.255s", hp->watch_dir,
                 ie->name);
        hotplug_enqueue(hp, action, path);
    }
    return 0;
}

/* --- udev backend -------------------------------------------------------------- */

#ifdef VPAD_HAVE_UDEV
static int hotplug_init_udev(struct hotplug *hp)
{
    struct udev *udev = udev_new();
    if (udev == NULL) {
        log_warn("udev_new() failed; hotplug falls back to inotify");
        return -ENOMEM;
    }
    struct udev_monitor *mon = udev_monitor_new_from_netlink(udev, "kernel");
    if (mon == NULL) {
        log_warn("creating the udev monitor failed; hotplug falls back to "
                 "inotify");
        udev_unref(udev);
        return -EIO;
    }
    if (udev_monitor_filter_add_match_subsystem_devtype(mon, "input",
                                                        NULL) < 0 ||
        udev_monitor_enable_receiving(mon) < 0) {
        log_warn("arming the udev monitor failed; hotplug falls back to "
                 "inotify");
        udev_monitor_unref(mon);
        udev_unref(udev);
        return -EIO;
    }

    int fd = udev_monitor_get_fd(mon);
    int flags = fcntl(fd, F_GETFL);
    if (flags >= 0) {
        if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
            log_warn("setting the udev monitor fd non-blocking failed: %s",
                     strerror(errno));
        }
    }

    hp->fd = fd;
    hp->wd = -1;
    hp->backend = HOTPLUG_BACKEND_UDEV;
    hp->watch_dir[0] = '\0';
    hp->udev = udev;
    hp->monitor = mon;
    hp->head = 0u;
    hp->count = 0u;
    log_info("hotplug backend: udev monitor (input subsystem)");
    return 0;
}

static int udev_next(struct hotplug *hp, struct hotplug_event *out)
{
    struct udev_monitor *mon = (struct udev_monitor *)hp->monitor;
    struct udev_device *dev = udev_monitor_receive_device(mon);
    if (dev == NULL) {
        return -EAGAIN;
    }

    int rc = -EAGAIN;
    const char *devnode = udev_device_get_devnode(dev);
    const char *action = udev_device_get_action(dev);
    if (devnode != NULL && action != NULL &&
        strncmp(devnode, "/dev/input/" EVENT_NODE_PREFIX,
                strlen("/dev/input/" EVENT_NODE_PREFIX)) == 0) {
        enum hotplug_event_local {
            EV_IGNORED = 0,
            EV_ADD,
            EV_REMOVE
        } kind = EV_IGNORED;
        if (strcmp(action, "add") == 0) {
            kind = EV_ADD;
        } else if (strcmp(action, "remove") == 0) {
            kind = EV_REMOVE;
        }
        if (kind != EV_IGNORED) {
            out->action = (kind == EV_ADD) ? HOTPLUG_ADD : HOTPLUG_REMOVE;
            snprintf(out->path, sizeof(out->path), "%s", devnode);
            rc = 0;
        }
    }
    udev_device_unref(dev);
    return rc;
}
#endif /* VPAD_HAVE_UDEV */

/* --- public entry points -------------------------------------------------------- */

int hotplug_init(struct hotplug *hp, const char *watch_dir)
{
    if (hp == NULL) {
        return -EINVAL;
    }
    memset(hp, 0, sizeof(*hp));
    hp->fd = -1;
    hp->wd = -1;

#ifdef VPAD_HAVE_UDEV
    if (hotplug_init_udev(hp) == 0) {
        return 0;
    }
#endif
    return hotplug_init_inotify(hp, watch_dir);
}

int hotplug_next(struct hotplug *hp, struct hotplug_event *out)
{
    if (hp == NULL || out == NULL || hp->fd < 0) {
        return -EINVAL;
    }

    for (;;) {
        if (hp->count > 0u) {
            out->action = hp->pending[hp->head].action;
            snprintf(out->path, sizeof(out->path), "%s",
                     hp->pending[hp->head].path);
            hp->head = (hp->head + 1u) % HOTPLUG_PENDING_MAX;
            hp->count--;
            return 0;
        }

#ifdef VPAD_HAVE_UDEV
        if (hp->backend == HOTPLUG_BACKEND_UDEV) {
            return udev_next(hp, out);
        }
#endif
        int rc = inotify_drain(hp);
        if (rc != 0) {
            return rc;
        }
        if (hp->count == 0u) {
            return -EAGAIN;
        }
    }
}

void hotplug_shutdown(struct hotplug *hp)
{
    if (hp == NULL || hp->fd < 0) {
        return;
    }
#ifdef VPAD_HAVE_UDEV
    if (hp->backend == HOTPLUG_BACKEND_UDEV) {
        if (hp->monitor != NULL) {
            udev_monitor_unref((struct udev_monitor *)hp->monitor);
        }
        if (hp->udev != NULL) {
            udev_unref((struct udev *)hp->udev);
        }
        hp->monitor = NULL;
        hp->udev = NULL;
        /* The monitor fd is owned (and closed) by libudev. */
        hp->fd = -1;
        hp->backend = HOTPLUG_BACKEND_NONE;
        return;
    }
#endif
    if (hp->wd >= 0 && inotify_rm_watch(hp->fd, hp->wd) != 0) {
        log_debug("inotify_rm_watch on '%s' failed: %s", hp->watch_dir,
                  strerror(errno));
    }
    if (close(hp->fd) != 0) {
        log_warn("closing the hotplug fd failed: %s", strerror(errno));
    }
    hp->fd = -1;
    hp->wd = -1;
    hp->backend = HOTPLUG_BACKEND_NONE;
}
