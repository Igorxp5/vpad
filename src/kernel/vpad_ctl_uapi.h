/* vpad_ctl_uapi.h - shared ABI between the vpad kernel sink module and
 * the userspace daemon. Included by both sides; must stay freestanding.
 *
 * The module owns persistent virtual Xbox 360 pads (input devices) that
 * survive daemon restarts. The daemon talks to it through a character
 * device (default /dev/vpad-ctl) with fixed-size records: one open()ed
 * file represents one sink; the module keeps the device alive when the
 * file is closed. See docs/ARCHITECTURE.md §5.6.
 *
 * All fields are native-endian, fixed-width, aligned; every record is
 * exactly VPAD_CTL_RECORD_SIZE bytes and both sides static-assert it.
 */
#ifndef VPAD_CTL_UAPI_H
#define VPAD_CTL_UAPI_H

#ifdef __KERNEL__
#include <linux/types.h>
#else
#include <stdint.h>
typedef uint8_t __u8;
typedef int8_t __s8;
typedef uint16_t __u16;
typedef int16_t __s16;
typedef uint32_t __u32;
typedef int32_t __s32;
#endif

#define VPAD_CTL_DEVICE_NODE "/dev/vpad-ctl"
#define VPAD_CTL_RECORD_SIZE 440u /* sizeof(struct vpad_ctl_create); all
                                   records are padded to this size */
/* Absolute axis slots carried by a create record (the pad model has 8). */
#define VPAD_CTL_MAX_AXES 8u
/* Advertisable EV_KEY / EV_FF codes per create record (pad uses 11/2). */
#define VPAD_CTL_MAX_KEYS 32u
#define VPAD_CTL_MAX_FFS 16u

/* Record types (byte 0 of every record). */
enum vpad_ctl_record_type {
    /* userspace -> kernel */
    VPAD_CTL_REC_CREATE = 1,     /* declare/adopt the pad for `slot` */
    VPAD_CTL_REC_DESTROY = 2,    /* explicitly remove the pad for `slot` */
    VPAD_CTL_REC_EMIT = 3,       /* forward one struct input_event */
    VPAD_CTL_REC_FF_REPLY = 4,   /* answer one queued FF request */
    VPAD_CTL_REC_QUERY = 7,      /* ask which pad (if any) owns a slot */
    /* kernel -> userspace */
    VPAD_CTL_REC_CREATE_RESULT = 5, /* answer to CREATE */
    VPAD_CTL_REC_FF_REQUEST = 6,    /* FF upload/erase/play request */
    VPAD_CTL_REC_QUERY_RESULT = 8   /* answer to QUERY */
};

/* FF request kinds (FF_REPLY.kind must echo the request's kind). */
enum vpad_ctl_ff_kind {
    VPAD_CTL_FF_UPLOAD = 1,
    VPAD_CTL_FF_ERASE = 2,
    VPAD_CTL_FF_PLAY = 3
};

/* CREATE: declare the pad this file owns. If `slot` already has a pad,
 * the module re-adopts it (persistent across daemon restarts) but only
 * when identity (bustype, vendor, product, version, name, phys) matches
 * exactly; a mismatch is rejected with -EEXIST so the daemon can fall
 * back. The capability tables (keys, axes, FF types) are applied to a
 * newly created pad; on re-adopt they must match the existing pad's
 * advertisement exactly (checked: count and code of every axis and FF
 * type; key codes are a subset check). */
struct vpad_ctl_create {
    __u8 type;                   /* VPAD_CTL_REC_CREATE */
    __u8 slot;                   /* 1-based slot number, 0 is invalid */
    __u16 bustype;               /* e.g. BUS_USB */
    __u16 vendor;
    __u16 product;
    __u16 version;
    __u8 name[64];               /* NUL-terminated device name */
    __u8 phys[64];               /* NUL-terminated phys id */
    __u32 n_abs;                 /* 1..VPAD_CTL_MAX_AXES */
    /* n_abs entries, packed as { u32 code; s32 min; s32 max; s32 fuzz;
     * s32 flat; s32 resolution } each (struct vpad_ctl_abs). */
    __s32 abs[6 * VPAD_CTL_MAX_AXES];
    __u32 n_keys;                /* 0..VPAD_CTL_MAX_KEYS */
    __u16 key_codes[VPAD_CTL_MAX_KEYS]; /* EV_KEY codes to advertise */
    __u32 n_ff;                  /* 0..VPAD_CTL_MAX_FFS */
    __u16 ff_codes[VPAD_CTL_MAX_FFS];   /* EV_FF codes to advertise */
};

/* Common record header (byte 0 selects the record struct). Every record
 * struct is padded to exactly VPAD_CTL_RECORD_SIZE so read/write always
 * transfer whole records. */
struct vpad_ctl_record {
    __u8 type;
};

/* One axis description, mirrors struct input_absinfo (used inside the
 * abs array of CREATE, 24 bytes per entry). */
struct vpad_ctl_abs {
    __u32 code;
    __s32 minimum;
    __s32 maximum;
    __s32 fuzz;
    __s32 flat;
    __s32 resolution;
};

/* DESTROY: remove the pad for `slot` (the only path that destroys a
 * persistent pad besides module removal). */
struct vpad_ctl_destroy {
    __u8 type;                   /* VPAD_CTL_REC_DESTROY */
    __u8 slot;
    __u8 pad_[438];
};

/* EMIT: one input event forwarded to the pad (EV_KEY/EV_ABS/EV_SYN). */
struct vpad_ctl_emit {
    __u8 type;                   /* VPAD_CTL_REC_EMIT */
    __u8 slot;
    __u16 ev_type;               /* EV_KEY / EV_ABS / EV_SYN */
    __u16 ev_code;
    __s32 value;
    __u8 pad_[428];
};

/* FF_REPLY: answer one queued FF_REQUEST. `effect_id` is the pad-side id
 * assigned by the kernel ff-core (echoed from the request). */
struct vpad_ctl_ff_reply {
    __u8 type;                   /* VPAD_CTL_REC_FF_REPLY */
    __u8 slot;
    __u8 kind;                   /* enum vpad_ctl_ff_kind, echoed */
    __u32 request_id;            /* echoed from the request */
    __s32 retval;                /* 0 = accepted, negative errno = refused */
    __u32 effect_id;             /* echoed from the request */
    __u8 pad_[424];
};

/* CREATE_RESULT: outcome of CREATE. `reused` is 1 when an existing
 * persistent pad was re-adopted instead of a new pad being created. */
struct vpad_ctl_create_result {
    __u8 type;                   /* VPAD_CTL_REC_CREATE_RESULT */
    __u8 slot;
    __s32 result;                /* 0 = ok, negative errno = refused */
    __u32 reused;                /* 1 = persistent pad re-adopted */
    __u8 pad_[428];
};

/* FF_REQUEST: ff-core asks userspace to carry out one FF operation.
 * Requests are queued per file and pollable; the module never blocks on
 * them. If the owning file closes, pending unanswered requests are
 * dropped (the pad stays usable; ff-core just loses those effects). */
struct vpad_ctl_ff_request {
    __u8 type;                   /* VPAD_CTL_REC_FF_REQUEST */
    __u8 slot;
    __u8 kind;                   /* enum vpad_ctl_ff_kind */
    __u32 request_id;            /* unique per file, echoed in FF_REPLY */
    __u32 effect_id;             /* ff-core effect id */
    __u16 ff_type;               /* FF_RUMBLE / FF_CONSTANT / ... (upload) */
    __u16 ff_direction;          /* effect.direction (upload) */
    __u16 weak_magnitude;        /* rumble.u16_weak (upload) */
    __u16 strong_magnitude;      /* rumble.u16_strong (upload) */
    __u32 period;                /* effect.replay.length us (upload) */
    __u8 pad_[416];
};

/* QUERY: report the pad currently owning `slot`. The answer is always
 * exactly one QUERY_RESULT (result 0 = present, -ENODEV = empty slot).
 * Pads created through this module have no parent device, so they carry
 * no /sys device/uevent node; QUERY is the only handle userspace has on
 * a pad while no daemon owns it (test cleanup, persistence checks). */
struct vpad_ctl_query {
    __u8 type;                   /* VPAD_CTL_REC_QUERY */
    __u8 slot;
    __u8 pad_[438];
};

/* QUERY_RESULT: outcome of QUERY. `birth_ms` is the pad creation time in
 * milliseconds since boot (ktime boot clock): it is stable while the
 * input device stays registered, so comparing it across a daemon restart
 * proves the pad was kept, not destroyed and recreated. Zero when the
 * slot is empty. */
struct vpad_ctl_query_result {
    __u8 type;                   /* VPAD_CTL_REC_QUERY_RESULT */
    __u8 slot;
    __s32 result;                /* 0 = pad present, -ENODEV = slot empty */
    __u16 bustype;
    __u16 vendor;
    __u16 product;
    __u16 version;
    __u8 name[64];               /* NUL-terminated device name (present) */
    __u8 phys[64];               /* NUL-terminated phys id (present) */
    __u64 birth_ms;              /* creation time, ms since boot clock */
    __u8 pad_[288];
};

/* Any record, padded to the ABI size (convenience for readers). */
union vpad_ctl_any {
    struct vpad_ctl_record hdr;
    struct vpad_ctl_create create;
    struct vpad_ctl_destroy destroy;
    struct vpad_ctl_emit emit;
    struct vpad_ctl_ff_reply ff_reply;
    struct vpad_ctl_query query;
    struct vpad_ctl_create_result create_result;
    struct vpad_ctl_ff_request ff_request;
    struct vpad_ctl_query_result query_result;
};

#endif /* VPAD_CTL_UAPI_H */
