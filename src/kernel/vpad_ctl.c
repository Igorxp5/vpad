// SPDX-License-Identifier: GPL-2.0
/* vpad_ctl - persistent virtual pad sink for the vpad daemon.
 *
 * This module owns virtual input devices (Xbox 360 pad model) that stay
 * alive while the module is loaded, independently of the daemon: closing
 * the controlling file (daemon restart, crash) does NOT remove the pad.
 * Policy, mapping and the force-feedback translation stay in userspace;
 * the module only owns the devices and shuttles records (see
 * vpad_ctl_uapi.h and docs/ARCHITECTURE.md §5.6).
 *
 * One open() of /dev/vpad-ctl == one sink. The most recent CREATE wins
 * device ownership; reads deliver the per-file queue (CREATE_RESULT and
 * FF_REQUEST records), writes consume fixed-size records.
 */

#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/slab.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/uaccess.h>
#include <linux/poll.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/wait.h>
#include <linux/jiffies.h>
#include <linux/input.h>
#include <linux/build_bug.h>
#include <linux/timekeeping.h>

#include "vpad_ctl_uapi.h"

static_assert(sizeof(struct vpad_ctl_create) == VPAD_CTL_RECORD_SIZE,
              "vpad_ctl create record does not match the ABI size");
static_assert(sizeof(struct vpad_ctl_query_result) == VPAD_CTL_RECORD_SIZE,
              "vpad_ctl query result record does not match the ABI size");

#define DRV_NAME "vpad_ctl"
/* Node/device-instance name: the ABI node is /dev/vpad-ctl (uapi
 * VPAD_CTL_DEVICE_NODE); the underscore form is only the module and
 * class name, else udev would never apply the 99-vpad-ctl rule. */
#define NODE_NAME "vpad-ctl"
#define FF_EFFECTS_MAX 16

static uint max_devices = 16;
module_param(max_devices, uint, 0444);
MODULE_PARM_DESC(max_devices, "Maximum number of persistent pads the module owns");

static int major;
static struct class *cls;
static struct cdev ctl_cdev;
static DEFINE_MUTEX(dev_list_lock);
static LIST_HEAD(dev_list);

/* --- per-file state (one open() == one sink) ------------------------------ */

struct vpad_ctl_queue_rec {
    struct list_head node;
    u8 data[VPAD_CTL_RECORD_SIZE];
};

struct vpad_ctl_file {
    struct mutex lock;             /* guards queue */
    spinlock_t qlock;              /* guards queue for atomic producers */
    wait_queue_head_t wait;
    struct list_head queue;
    size_t queued;
    u32 next_request_id;
};

/* --- per-device state (persists across file close) ------------------------ */

struct vpad_ctl_dev {
    struct list_head node;
    struct input_dev *idev;
    unsigned int slot;
    u64 birth_ms;                /* ktime boot ms at creation (QUERY ABI) */
    struct vpad_ctl_file __rcu *owner; /* most recent CREATE; NULL = orphan */
    struct list_head owners;       /* vpad_ctl_ff_link, files owning FF routing */
    u16 *key_codes;                /* advertisement, for re-adopt checks */
    unsigned int n_keys;
    struct vpad_ctl_abs *axes;
    unsigned int n_axes;
    u16 *ff_codes;
    unsigned int n_ffs;
};

struct vpad_ctl_ff_link {
    struct list_head node;
    struct vpad_ctl_file *file;
};

static void vpad_ctl_queue_free(struct vpad_ctl_file *f)
{
    struct vpad_ctl_queue_rec *rec, *tmp;
    unsigned long flags;

    spin_lock_irqsave(&f->qlock, flags);
    list_for_each_entry_safe(rec, tmp, &f->queue, node) {
        list_del(&rec->node);
        f->queued--;
        kfree(rec);
    }
    spin_unlock_irqrestore(&f->qlock, flags);
}

/* Queue one record to a file's read queue. Safe under atomic context
 * (called from ff-core callbacks holding the input device lock). */
static int vpad_ctl_queue_put(struct vpad_ctl_file *f, const void *rec)
{
    struct vpad_ctl_queue_rec *qr;
    unsigned long flags;

    qr = kmalloc(sizeof(*qr), GFP_ATOMIC);
    if (!qr)
        return -ENOMEM;
    memcpy(qr->data, rec, VPAD_CTL_RECORD_SIZE);

    spin_lock_irqsave(&f->qlock, flags);
    list_add_tail(&qr->node, &f->queue);
    f->queued++;
    spin_unlock_irqrestore(&f->qlock, flags);

    wake_up_interruptible(&f->wait);
    return 0;
}

/* Drop queued records for one slot (the owner changed mid-flight). */
static void vpad_ctl_queue_drop_slot(struct vpad_ctl_file *f, unsigned int slot)
{
    struct vpad_ctl_queue_rec *rec, *tmp;
    unsigned long flags;
    size_t dropped = 0;

    spin_lock_irqsave(&f->qlock, flags);
    list_for_each_entry_safe(rec, tmp, &f->queue, node) {
        const struct vpad_ctl_ff_request *req = (const void *)rec->data;

        if (req->type == VPAD_CTL_REC_FF_REQUEST && req->slot == slot) {
            list_del(&rec->node);
            f->queued--;
            dropped++;
            kfree(rec);
        }
    }
    spin_unlock_irqrestore(&f->qlock, flags);
    if (dropped)
        pr_info(DRV_NAME ": dropped %zu unanswered FF request(s) for slot %u after an ownership change\n",
                dropped, slot);
}

static struct vpad_ctl_dev *vpad_ctl_find(unsigned int slot)
{
    struct vpad_ctl_dev *dev;

    lockdep_assert_held(&dev_list_lock);
    list_for_each_entry(dev, &dev_list, node) {
        if (dev->slot == slot)
            return dev;
    }
    return NULL;
}

/* --- force feedback (ff-core callbacks -> userspace queue) ---------------- */

static struct vpad_ctl_file *vpad_ctl_current_owner(struct input_dev *idev)
{
    struct vpad_ctl_dev *dev = input_get_drvdata(idev);

    return rcu_dereference_check(dev->owner,
                                 mutex_is_locked(&dev_list_lock) ||
                                 rcu_read_lock_held());
}

static int vpad_ctl_ff_send(struct input_dev *idev, u8 kind,
                            const struct ff_effect *effect,
                            u16 weak, u16 strong, u32 period)
{
    struct vpad_ctl_dev *dev = input_get_drvdata(idev);
    struct vpad_ctl_file *owner;
    struct vpad_ctl_ff_request req;
    int ret;

    memset(&req, 0, sizeof(req));
    req.type = VPAD_CTL_REC_FF_REQUEST;
    req.slot = (__u8)dev->slot;
    req.kind = kind;
    req.effect_id = (__u32)(effect ? effect->id : 0);
    if (effect) {
        req.ff_type = (__u16)effect->type;
        req.ff_direction = (__u16)effect->direction;
        req.period = period;
        req.weak_magnitude = weak;
        req.strong_magnitude = strong;
    } else {
        req.weak_magnitude = weak;
        req.strong_magnitude = strong;
    }

    rcu_read_lock();
    owner = vpad_ctl_current_owner(idev);
    if (!owner) {
        rcu_read_unlock();
        /* No daemon attached: drop; the pad stays usable. */
        return -ENODEV;
    }
    req.request_id = ++owner->next_request_id;
    ret = vpad_ctl_queue_put(owner, &req);
    rcu_read_unlock();
    return ret;
}

static int vpad_ctl_ff_upload(struct input_dev *idev,
                              struct ff_effect *effect,
                              struct ff_effect *old)
{
    u16 weak = 0, strong = 0;
    u32 period = 0;

    (void)old;
    if (effect->type == FF_RUMBLE) {
        weak = effect->u.rumble.weak_magnitude;
        strong = effect->u.rumble.strong_magnitude;
        period = effect->replay.length;
    } else if (effect->type == FF_CONSTANT) {
        strong = (__u16)((u32)(s16)effect->u.constant.level * 0xFFFFu / 1000u);
        period = effect->replay.length;
    }
    /* Fire-and-forget: the request is queued for userspace to translate
     * and forward to the physical device. */
    return vpad_ctl_ff_send(idev, VPAD_CTL_FF_UPLOAD, effect, weak, strong,
                            period);
}

static int vpad_ctl_ff_erase(struct input_dev *idev, int effect_id)
{
    struct ff_effect ef;

    memset(&ef, 0, sizeof(ef));
    ef.id = effect_id;
    return vpad_ctl_ff_send(idev, VPAD_CTL_FF_ERASE, &ef, 0, 0, 0);
}

static int vpad_ctl_ff_playback(struct input_dev *idev, int effect_id,
                                int value)
{
    struct ff_effect ef;

    memset(&ef, 0, sizeof(ef));
    ef.id = effect_id;
    (void)value; /* start/stop: userspace replays the effect it remembers */
    return vpad_ctl_ff_send(idev, VPAD_CTL_FF_PLAY, &ef, 0, 0, 0);
}

/* This kernel's ff-core stores the driver callbacks directly in
 * struct ff_device (no separate ff_ops object). */
static const struct ff_device vpad_ctl_ff_dev = {
    .upload = vpad_ctl_ff_upload,
    .erase = vpad_ctl_ff_erase,
    .playback = vpad_ctl_ff_playback,
};

/* --- record handling ------------------------------------------------------- */

static bool create_matches_existing(const struct vpad_ctl_dev *dev,
                                    const struct vpad_ctl_create *cr)
{
    unsigned int i, j;
    bool ok = true;

    if (dev->idev->id.bustype != cr->bustype ||
        dev->idev->id.vendor != cr->vendor ||
        dev->idev->id.product != cr->product ||
        dev->idev->id.version != cr->version ||
        strcmp(dev->idev->name, (const char *)cr->name) != 0 ||
        strcmp(dev->idev->phys, (const char *)cr->phys) != 0)
        return false;

    if (dev->n_axes != cr->n_abs || dev->n_ffs != cr->n_ff)
        return false;
    for (i = 0; i < dev->n_axes && ok; i++) {
        const struct vpad_ctl_abs *want =
            (const struct vpad_ctl_abs *)&cr->abs[i * 6];
        const struct vpad_ctl_abs *have = &dev->axes[i];

        if (have->code != want->code || have->minimum != want->minimum ||
            have->maximum != want->maximum || have->fuzz != want->fuzz ||
            have->flat != want->flat || have->resolution != want->resolution)
            ok = false;
    }
    for (i = 0; i < dev->n_ffs && ok; i++) {
        if (dev->ff_codes[i] != cr->ff_codes[i])
            ok = false;
    }
    /* Key advertisement: same set of codes, order-insensitive. */
    if (dev->n_keys != cr->n_keys)
        ok = false;
    for (i = 0; i < dev->n_keys && ok; i++) {
        bool found = false;

        for (j = 0; j < cr->n_keys; j++) {
            if (cr->key_codes[j] == dev->key_codes[i]) {
                found = true;
                break;
            }
        }
        if (!found)
            ok = false;
    }
    return ok;
}

static int create_record_validate(const struct vpad_ctl_create *cr)
{
    unsigned int i;

    if (cr->slot == 0 || cr->slot > max_devices)
        return -EINVAL;
    if (cr->name[sizeof(cr->name) - 1] != '\0' || cr->name[0] == '\0')
        return -EINVAL;
    if (cr->phys[sizeof(cr->phys) - 1] != '\0')
        return -EINVAL;
    if (cr->n_abs == 0 || cr->n_abs > VPAD_CTL_MAX_AXES)
        return -EINVAL;
    if (cr->n_keys > VPAD_CTL_MAX_KEYS || cr->n_ff > VPAD_CTL_MAX_FFS)
        return -EINVAL;
    for (i = 0; i < cr->n_abs; i++) {
        const struct vpad_ctl_abs *a =
            (const struct vpad_ctl_abs *)&cr->abs[i * 6];

        if (a->code > ABS_MAX || a->minimum >= a->maximum)
            return -EINVAL;
    }
    for (i = 0; i < cr->n_keys; i++) {
        if (cr->key_codes[i] > KEY_MAX)
            return -EINVAL;
    }
    for (i = 0; i < cr->n_ff; i++) {
        if (cr->ff_codes[i] > FF_MAX)
            return -EINVAL;
    }
    return 0;
}

static void vpad_ctl_dev_destroy(struct vpad_ctl_dev *dev)
{
    list_del(&dev->node);
    input_unregister_device(dev->idev);
    kfree(dev->key_codes);
    kfree(dev->axes);
    kfree(dev->ff_codes);
    kfree(dev);
}

/* CREATE handling; queues the CREATE_RESULT to filp. Returns 0. */
static int handle_create(struct vpad_ctl_file *f, struct file *filp,
                         const struct vpad_ctl_create *cr)
{
    struct vpad_ctl_dev *dev;
    struct vpad_ctl_create_result res;
    struct vpad_ctl_ff_link *link;
    u32 reused = 0;
    int ret;

    ret = create_record_validate(cr);
    if (ret)
        goto reply;

    mutex_lock(&dev_list_lock);
    dev = vpad_ctl_find(cr->slot);
    if (dev) {
        /* Persistent pad exists: re-adopt only when it is identical. */
        if (!create_matches_existing(dev, cr)) {
            ret = -EEXIST;
            pr_warn(DRV_NAME ": slot %u already has pad '%s' with a "
                    "different identity/capabilities; refusing adopt\n",
                    cr->slot, dev->idev->name);
            mutex_unlock(&dev_list_lock);
            goto reply;
        }
        /* Ownership moves to this file; drop its stale FF answers. */
        if (rcu_dereference_protected(dev->owner,
                                      lockdep_is_held(&dev_list_lock)) != f) {
            struct vpad_ctl_ff_link *tmp;

            list_for_each_entry_safe(link, tmp, &dev->owners, node) {
                if (link->file == f) {
                    list_del(&link->node);
                    kfree(link);
                } else if (link->file) {
                    vpad_ctl_queue_drop_slot(link->file, cr->slot);
                }
            }
            link = kmalloc(sizeof(*link), GFP_KERNEL);
            if (link) {
                link->file = f;
                list_add(&link->node, &dev->owners);
            }
            rcu_assign_pointer(dev->owner, link ? f : NULL);
            synchronize_rcu();
        }
        ret = 0;
        reused = 1;
        pr_info(DRV_NAME ": slot %u pad '%s' re-adopted (kept alive across "
                "daemon restarts)\n", cr->slot, dev->idev->name);
        mutex_unlock(&dev_list_lock);
        goto reply;
    }

    if (list_count_nodes(&dev_list) >= max_devices) {
        ret = -ENOSPC;
        pr_warn(DRV_NAME ": cannot create pad '%s': module limit of %u "
                "devices reached\n", (const char *)cr->name, max_devices);
        mutex_unlock(&dev_list_lock);
        goto reply;
    }

    dev = kzalloc(sizeof(*dev), GFP_KERNEL);
    if (!dev) {
        ret = -ENOMEM;
        mutex_unlock(&dev_list_lock);
        goto reply;
    }
    dev->key_codes = kcalloc(cr->n_keys, sizeof(*dev->key_codes), GFP_KERNEL);
    dev->axes = kcalloc(cr->n_abs, sizeof(*dev->axes), GFP_KERNEL);
    dev->ff_codes = kcalloc(cr->n_ff, sizeof(*dev->ff_codes), GFP_KERNEL);
    INIT_LIST_HEAD(&dev->owners);
    if ((cr->n_keys && !dev->key_codes) || (cr->n_abs && !dev->axes) ||
        (cr->n_ff && !dev->ff_codes)) {
        ret = -ENOMEM;
        kfree(dev->key_codes);
        kfree(dev->axes);
        kfree(dev->ff_codes);
        kfree(dev);
        mutex_unlock(&dev_list_lock);
        goto reply;
    }

    dev->idev = input_allocate_device();
    if (!dev->idev) {
        ret = -ENOMEM;
        kfree(dev->key_codes);
        kfree(dev->axes);
        kfree(dev->ff_codes);
        kfree(dev);
        mutex_unlock(&dev_list_lock);
        goto reply;
    }

    dev->idev->name = kstrndup((const char *)cr->name, sizeof(cr->name) - 1,
                               GFP_KERNEL);
    if (!dev->idev->name) {
        ret = -ENOMEM;
        input_free_device(dev->idev);
        kfree(dev->key_codes);
        kfree(dev->axes);
        kfree(dev->ff_codes);
        kfree(dev);
        mutex_unlock(&dev_list_lock);
        goto reply;
    }
    dev->idev->phys = kstrndup((const char *)cr->phys, sizeof(cr->phys) - 1,
                               GFP_KERNEL);
    if (!dev->idev->phys) {
        ret = -ENOMEM;
        kfree((void *)dev->idev->name);
        input_free_device(dev->idev);
        kfree(dev->key_codes);
        kfree(dev->axes);
        kfree(dev->ff_codes);
        kfree(dev);
        mutex_unlock(&dev_list_lock);
        goto reply;
    }
    dev->idev->id.bustype = cr->bustype;
    dev->idev->id.vendor = cr->vendor;
    dev->idev->id.product = cr->product;
    dev->idev->id.version = cr->version;

    __set_bit(EV_KEY, dev->idev->evbit);
    __set_bit(EV_ABS, dev->idev->evbit);
    if (cr->n_ff)
        __set_bit(EV_FF, dev->idev->evbit);
    __set_bit(EV_SYN, dev->idev->evbit);

    for (unsigned int i = 0; i < cr->n_keys; i++) {
        dev->key_codes[i] = cr->key_codes[i];
        __set_bit(cr->key_codes[i], dev->idev->keybit);
    }
    dev->n_keys = cr->n_keys;

    for (unsigned int i = 0; i < cr->n_abs; i++) {
        const struct vpad_ctl_abs *a =
            (const struct vpad_ctl_abs *)&cr->abs[i * 6];

        dev->axes[i] = *a;
        input_set_abs_params(dev->idev, a->code, a->minimum, a->maximum,
                             a->fuzz, a->flat);
        input_abs_set_res(dev->idev, a->code, a->resolution);
    }
    dev->n_axes = cr->n_abs;

    for (unsigned int i = 0; i < cr->n_ff; i++) {
        dev->ff_codes[i] = cr->ff_codes[i];
        __set_bit(cr->ff_codes[i], dev->idev->ffbit);
    }
    dev->n_ffs = cr->n_ff;

    input_set_drvdata(dev->idev, dev);
    dev->slot = cr->slot;
    dev->birth_ms = ktime_get_boottime_ns() / 1000000ULL;

    ret = input_register_device(dev->idev);
    if (ret) {
        pr_err(DRV_NAME ": input_register_device for '%s' failed: %d\n",
               (const char *)cr->name, ret);
        kfree((void *)dev->idev->phys);
        kfree((void *)dev->idev->name);
        input_free_device(dev->idev);
        kfree(dev->key_codes);
        kfree(dev->axes);
        kfree(dev->ff_codes);
        kfree(dev);
        mutex_unlock(&dev_list_lock);
        goto reply;
    }

    if (cr->n_ff) {
        ret = input_ff_create(dev->idev, FF_EFFECTS_MAX);
        if (ret) {
            pr_err(DRV_NAME ": input_ff_create for '%s' failed: %d\n",
                   (const char *)cr->name, ret);
            input_unregister_device(dev->idev);
            kfree(dev->key_codes);
            kfree(dev->axes);
            kfree(dev->ff_codes);
            kfree(dev);
            mutex_unlock(&dev_list_lock);
            goto reply;
        }
        dev->idev->ff->upload = vpad_ctl_ff_dev.upload;
        dev->idev->ff->erase = vpad_ctl_ff_dev.erase;
        dev->idev->ff->playback = vpad_ctl_ff_dev.playback;
        dev->idev->ff->private = dev;
    }

    link = kmalloc(sizeof(*link), GFP_KERNEL);
    if (link) {
        link->file = f;
        list_add(&link->node, &dev->owners);
    }
    RCU_INIT_POINTER(dev->owner, link ? f : NULL);

    list_add_tail(&dev->node, &dev_list);
    mutex_unlock(&dev_list_lock);

    ret = 0;
    reused = 0;
    pr_info(DRV_NAME ": created persistent pad '%s' (slot %u, vendor 0x%04x "
            "product 0x%04x version 0x%04x)\n", (const char *)cr->name,
            cr->slot, cr->vendor, cr->product, cr->version);

reply:
    /* Clear the whole record first, then set every field: assigning to
     * res before this point (as an earlier revision did) is silently
     * undone by the memset. */
    memset(&res, 0, sizeof(res));
    res.type = VPAD_CTL_REC_CREATE_RESULT;
    res.slot = cr->slot;
    res.result = (__s32)ret;
    res.reused = ret ? 0 : reused;
    vpad_ctl_queue_put(f, &res);
    return 0;
}

static int handle_destroy(struct vpad_ctl_file *f, unsigned int slot)
{
    struct vpad_ctl_dev *dev;
    struct vpad_ctl_ff_link *link, *tmp;

    mutex_lock(&dev_list_lock);
    dev = vpad_ctl_find(slot);
    if (!dev) {
        mutex_unlock(&dev_list_lock);
        pr_debug(DRV_NAME ": DESTROY for unknown slot %u ignored\n", slot);
        return 0;
    }
    list_for_each_entry_safe(link, tmp, &dev->owners, node) {
        if (link->file)
            vpad_ctl_queue_drop_slot(link->file, slot);
        list_del(&link->node);
        kfree(link);
    }
    vpad_ctl_dev_destroy(dev);
    mutex_unlock(&dev_list_lock);
    pr_info(DRV_NAME ": destroyed persistent pad for slot %u\n", slot);
    (void)f;
    return 0;
}

static int handle_emit(struct file *filp, const struct vpad_ctl_emit *em)
{
    struct vpad_ctl_dev *dev;

    if (em->ev_type != EV_KEY && em->ev_type != EV_ABS &&
        em->ev_type != EV_SYN)
        return -EINVAL;

    /* Keep dev_list_lock across input_event(): a concurrent DESTROY or
     * module unload must not be able to free the device (and its
     * input_dev) while we are injecting into it. input_event() is safe
     * to call under a mutex (as ordinary drivers do). */
    mutex_lock(&dev_list_lock);
    dev = vpad_ctl_find(em->slot);
    if (!dev) {
        mutex_unlock(&dev_list_lock);
        return -ENODEV;
    }
    input_event(dev->idev, em->ev_type, em->ev_code, em->value);
    mutex_unlock(&dev_list_lock);
    (void)filp;
    return 0;
}

/* QUERY handling; always queues exactly one QUERY_RESULT to f. */
static int handle_query(struct vpad_ctl_file *f, unsigned int slot)
{
    struct vpad_ctl_query_result res;
    struct vpad_ctl_dev *dev;

    memset(&res, 0, sizeof(res));
    res.type = VPAD_CTL_REC_QUERY_RESULT;
    res.slot = (__u8)slot;

    mutex_lock(&dev_list_lock);
    dev = slot ? vpad_ctl_find(slot) : NULL;
    if (!dev) {
        mutex_unlock(&dev_list_lock);
        res.result = -ENODEV;
        return vpad_ctl_queue_put(f, &res);
    }
    res.result = 0;
    res.bustype = dev->idev->id.bustype;
    res.vendor = dev->idev->id.vendor;
    res.product = dev->idev->id.product;
    res.version = dev->idev->id.version;
    strscpy((char *)res.name, dev->idev->name ? dev->idev->name : "",
            sizeof(res.name));
    strscpy((char *)res.phys, dev->idev->phys ? dev->idev->phys : "",
            sizeof(res.phys));
    res.birth_ms = dev->birth_ms;
    mutex_unlock(&dev_list_lock);
    return vpad_ctl_queue_put(f, &res);
}

static ssize_t vpad_ctl_write(struct file *filp, const char __user *buf,
                              size_t len, loff_t *ppos)
{
    struct vpad_ctl_file *f = filp->private_data;
    struct vpad_ctl_record hdr;
    size_t consumed = 0;

    while (len - consumed >= VPAD_CTL_RECORD_SIZE) {
        const char __user *rec = buf + consumed;
        int ret;

        if (get_user(hdr.type, &((const struct vpad_ctl_record __user *)rec)->type))
            return -EFAULT;

        switch (hdr.type) {
        case VPAD_CTL_REC_CREATE: {
            struct vpad_ctl_create cr;

            if (copy_from_user(&cr, rec, sizeof(cr)))
                return -EFAULT;
            handle_create(f, filp, &cr);
            break;
        }
        case VPAD_CTL_REC_DESTROY: {
            struct vpad_ctl_destroy d;

            if (copy_from_user(&d, rec, sizeof(d)))
                return -EFAULT;
            handle_destroy(f, d.slot);
            break;
        }
        case VPAD_CTL_REC_EMIT: {
            struct vpad_ctl_emit em;

            if (copy_from_user(&em, rec, sizeof(em)))
                return -EFAULT;
            ret = handle_emit(filp, &em);
            if (ret && ret != -ENODEV)
                pr_debug(DRV_NAME ": EMIT rejected: %d\n", ret);
            break;
        }
        case VPAD_CTL_REC_FF_REPLY:
            /* Fire-and-forget: userspace answers are not inspected. */
            break;
        case VPAD_CTL_REC_QUERY: {
            struct vpad_ctl_query q;

            if (copy_from_user(&q, rec, sizeof(q)))
                return -EFAULT;
            handle_query(f, q.slot);
            break;
        }
        default:
            pr_warn_ratelimited(DRV_NAME ": unknown record type %u from "
                                "userspace ignored\n", hdr.type);
            break;
        }
        consumed += VPAD_CTL_RECORD_SIZE;
    }
    return consumed;
}

static ssize_t vpad_ctl_read(struct file *filp, char __user *buf,
                             size_t len, loff_t *ppos)
{
    struct vpad_ctl_file *f = filp->private_data;
    size_t copied = 0;

    if (len < VPAD_CTL_RECORD_SIZE)
        return -EINVAL;

    while (copied + VPAD_CTL_RECORD_SIZE <= len) {
        struct vpad_ctl_queue_rec *rec;
        unsigned long flags;

        spin_lock_irqsave(&f->qlock, flags);
        rec = list_first_entry_or_null(&f->queue, struct vpad_ctl_queue_rec,
                                       node);
        if (rec) {
            list_del(&rec->node);
            f->queued--;
        }
        spin_unlock_irqrestore(&f->qlock, flags);

        if (!rec) {
            if (copied)
                break;
            if (filp->f_flags & O_NONBLOCK)
                return -EAGAIN;
            if (wait_event_interruptible(f->wait, !list_empty(&f->queue)))
                return -ERESTARTSYS;
            continue;
        }

        if (copy_to_user(buf + copied, rec->data, VPAD_CTL_RECORD_SIZE)) {
            kfree(rec);
            return -EFAULT;
        }
        kfree(rec);
        copied += VPAD_CTL_RECORD_SIZE;
    }
    return copied;
}

static __poll_t vpad_ctl_poll(struct file *filp, poll_table *wait)
{
    struct vpad_ctl_file *f = filp->private_data;
    __poll_t mask = EPOLLOUT | EPOLLWRNORM; /* writes never block */
    unsigned long flags;

    poll_wait(filp, &f->wait, wait);
    spin_lock_irqsave(&f->qlock, flags);
    if (!list_empty(&f->queue))
        mask |= EPOLLIN | EPOLLRDNORM;
    spin_unlock_irqrestore(&f->qlock, flags);
    return mask;
}

static int vpad_ctl_open(struct inode *inode, struct file *filp)
{
    struct vpad_ctl_file *f;

    f = kzalloc(sizeof(*f), GFP_KERNEL);
    if (!f)
        return -ENOMEM;
    mutex_init(&f->lock);
    spin_lock_init(&f->qlock);
    init_waitqueue_head(&f->wait);
    INIT_LIST_HEAD(&f->queue);
    f->next_request_id = 0;
    filp->private_data = f;
    return 0;
}

static int vpad_ctl_release(struct inode *inode, struct file *filp)
{
    struct vpad_ctl_file *f = filp->private_data;
    struct vpad_ctl_dev *dev;
    struct vpad_ctl_ff_link *link, *tmp;
    size_t alive = 0;

    mutex_lock(&dev_list_lock);
    list_for_each_entry(dev, &dev_list, node) {
        if (rcu_access_pointer(dev->owner) == f)
            rcu_assign_pointer(dev->owner, NULL);
        list_for_each_entry_safe(link, tmp, &dev->owners, node) {
            if (link->file == f) {
                list_del(&link->node);
                kfree(link);
            }
        }
        alive++;
    }
    mutex_unlock(&dev_list_lock);

    synchronize_rcu();
    vpad_ctl_queue_free(f);
    kfree(f);
    pr_info(DRV_NAME ": control file closed; %zu pad(s) stay alive\n", alive);
    return 0;
}

static const struct file_operations vpad_ctl_fops = {
    .owner = THIS_MODULE,
    .open = vpad_ctl_open,
    .release = vpad_ctl_release,
    .read = vpad_ctl_read,
    .write = vpad_ctl_write,
    .poll = vpad_ctl_poll,
};

static int __init vpad_ctl_init(void)
{
    dev_t devno;
    int ret;

    BUILD_BUG_ON(VPAD_CTL_RECORD_SIZE != 440);
    BUILD_BUG_ON(sizeof(struct vpad_ctl_create) != VPAD_CTL_RECORD_SIZE);
    BUILD_BUG_ON(sizeof(struct vpad_ctl_emit) != VPAD_CTL_RECORD_SIZE);
    BUILD_BUG_ON(sizeof(struct vpad_ctl_ff_request) != VPAD_CTL_RECORD_SIZE);
    BUILD_BUG_ON(sizeof(struct vpad_ctl_ff_reply) != VPAD_CTL_RECORD_SIZE);
    BUILD_BUG_ON(sizeof(struct vpad_ctl_create_result) != VPAD_CTL_RECORD_SIZE);

    ret = alloc_chrdev_region(&devno, 0, 1, DRV_NAME);
    if (ret)
        return ret;
    major = MAJOR(devno);

    cls = class_create(DRV_NAME);
    if (IS_ERR(cls)) {
        unregister_chrdev_region(devno, 1);
        return PTR_ERR(cls);
    }
    cls->devnode = NULL; /* udev rule ships group/mode; defaults are root-only */

    cdev_init(&ctl_cdev, &vpad_ctl_fops);
    ret = cdev_add(&ctl_cdev, devno, 1);
    if (ret) {
        class_destroy(cls);
        unregister_chrdev_region(devno, 1);
        return ret;
    }

    if (!device_create(cls, NULL, devno, NULL, NODE_NAME)) {
        cdev_del(&ctl_cdev);
        class_destroy(cls);
        unregister_chrdev_region(devno, 1);
        return -ENOMEM;
    }

    pr_info(DRV_NAME ": vpad persistent pad sink loaded (max_devices=%u)\n",
            max_devices);
    return 0;
}

static void __exit vpad_ctl_exit(void)
{
    struct vpad_ctl_dev *dev, *tmp;

    device_destroy(cls, MKDEV(major, 0));
    cdev_del(&ctl_cdev);

    mutex_lock(&dev_list_lock);
    list_for_each_entry_safe(dev, tmp, &dev_list, node) {
        struct vpad_ctl_ff_link *link, *ltmp;

        pr_info(DRV_NAME ": removing persistent pad '%s' on module unload\n",
                dev->idev->name);
        list_for_each_entry_safe(link, ltmp, &dev->owners, node) {
            list_del(&link->node);
            kfree(link);
        }
        /* Files may still be open; their release path will not touch the
         * device again because it is off dev_list. */
        rcu_assign_pointer(dev->owner, NULL);
        list_del(&dev->node);
        input_unregister_device(dev->idev);
        kfree(dev->key_codes);
        kfree(dev->axes);
        kfree(dev->ff_codes);
        kfree(dev);
    }
    mutex_unlock(&dev_list_lock);

    class_destroy(cls);
    unregister_chrdev_region(MKDEV(major, 0), 1);
    pr_info(DRV_NAME ": unloaded\n");
}

module_init(vpad_ctl_init);
module_exit(vpad_ctl_exit);

/* Release version, injected by the top-level Makefile from the root
 * VERSION file (-DVPAD_MODULE_VERSION via the generated Kbuild
 * fragment); the fallback only applies to a bare kbuild invocation.
 */
#ifndef VPAD_MODULE_VERSION
#define VPAD_MODULE_VERSION "0.0.0-unknown"
#endif

MODULE_DESCRIPTION("Persistent virtual pad sink for the vpad daemon");
MODULE_LICENSE("GPL");
MODULE_AUTHOR("Igorxp5 <rogixp5@gmail.com>");
MODULE_VERSION(VPAD_MODULE_VERSION);
