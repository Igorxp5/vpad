/* identity.h - composite physical device identity. Public interface only.
 * Skeleton: implemented in M2/M3; all functions currently return -ENOSYS. */
#ifndef VPAD_IDENTITY_H
#define VPAD_IDENTITY_H

#include <stdint.h>

#define VPAD_IDENTITY_KEY_MAX 128

/* One identity candidate or the canonical composite key. */
struct vpad_identity {
    char scheme[16];                   /* uniq, serial, path, vidpid, name */
    char key[VPAD_IDENTITY_KEY_MAX];   /* e.g. "vidpid:045e:028e" */
    uint16_t vendor;
    uint16_t product;
};

/* Build the canonical identity for an evdev node (M2). Returns 0 or a
 * negative errno; -ENOSYS until implemented. */
int identity_build(struct vpad_identity *out, const char *devnode);

/* Parse an identity string such as "uniq:aa:bb:cc:dd:ee:ff" (M3).
 * Returns 0 or a negative errno; -ENOSYS until implemented. */
int identity_parse(const char *text, struct vpad_identity *out);

#endif /* VPAD_IDENTITY_H */
