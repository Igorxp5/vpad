/* source_evdev.h - evdev physical source backend. Public interface only.
 * Implemented in M2 (open/probe/grab/read/resync, docs/ARCHITECTURE.md §8). */
#ifndef VPAD_SOURCE_EVDEV_H
#define VPAD_SOURCE_EVDEV_H

#include "config.h"
#include "mapping.h"
#include "source.h"

#include <linux/input.h>
#include <stdbool.h>
#include <stdint.h>

/* Name prefix of our own virtual pads; devices with this name are never
 * treated as physical sources (skip rule, docs/ARCHITECTURE.md §8.1). */
#define VPAD_OWN_PAD_PREFIX "v-pad Slot "

/* Steam Input's virtual gamepad identity (docs/RESEARCH.md §5.2). */
#define VPAD_STEAM_VENDOR  0x28deu
#define VPAD_STEAM_PRODUCT 0x11ffu

/* Fixed batch buffer size for one read() in the event hot path (no heap). */
#define VPAD_EVDEV_BATCH_EVENTS 64u

/* Identity and capabilities read from an open evdev fd (§8.1):
 * EVIOCGNAME, EVIOCGID, EVIOCGPHYS, EVIOCGUNIQ and EVIOCGBIT bitmaps. */
struct evdev_probe {
    char name[64];
    char phys[64];
    char uniq[64];
    uint16_t bustype;
    uint16_t vendor;
    uint16_t product;
    uint16_t version;
    bool has_ev_key;
    bool has_ev_abs;
    bool has_ev_ff;                    /* EV_FF advertised (M4) */
    unsigned char key_bits[KEY_MAX / 8u + 1u];
    unsigned char abs_bits[ABS_MAX / 8u + 1u];
    unsigned char ff_bits[FF_CNT];     /* FF_* capability bits (M4) */
};

struct source_evdev {
    struct source base;
    int fd;                            /* evdev fd, -1 when closed */
    bool grabbed;                      /* EVIOCGRAB currently held */
    bool dropped;                      /* SYN_DROPPED seen, resync pending */
    enum vpad_grab_failure grab_policy;
    const struct mapping_profile *profile; /* active mapping (M2: default) */
    struct input_id id;                /* identity from EVIOCGID */
    char uniq[64];                     /* EVIOCGUNIQ, empty when absent */
    struct input_event batch[VPAD_EVDEV_BATCH_EVENTS]; /* hot-path buffer */
};

/* Prepares an evdev source object (does not open the device yet). Sets the
 * built-in default mapping profile. Returns 0 or negative errno. */
int source_evdev_init(struct source_evdev *src, const char *devnode);

/* Selects the behavior when EVIOCGRAB fails during source_open(). */
void source_evdev_set_grab_policy(struct source_evdev *src,
                                  enum vpad_grab_failure policy);

/* Replaces the active mapping profile (M3: chosen per source by
 * mapping_select_profile()). NULL keeps the current profile. The profile
 * object must outlive the source (static built-in or daemon-owned
 * scratch slot). */
void source_evdev_set_profile(struct source_evdev *src,
                              const struct mapping_profile *profile);

/* Converts a probe result into the identity view used for matching
 * (§4.4). The strings point into the probe struct, which must outlive
 * the returned info. */
void source_evdev_info_from_probe(const struct evdev_probe *probe,
                                  struct vpad_device_info *out);

/* Adopts an already-open fd (deterministic test seam for fake fds such as
 * pipes, and for fds probed by the daemon before binding). No open,
 * grab or clock setup is performed by this call; source_open() finishes
 * the setup on an adopted fd without re-opening. */
int source_evdev_init_fd(struct source_evdev *src, int fd, const char *label);

/* Reads identity and capabilities from an open evdev fd. Returns 0 or a
 * negative errno (-ENOTTY for a non-evdev node). name/id are required;
 * phys/uniq are best-effort. */
int source_evdev_probe_fd(int fd, struct evdev_probe *out);

/* Candidate classification over probe results (§8.1). Pure, testable. */
bool source_evdev_has_joystick_bits(const struct evdev_probe *probe);
bool source_evdev_is_own_pad(const char *name);
bool source_evdev_is_steam_pad(const struct evdev_probe *probe);
bool source_evdev_is_candidate(const struct evdev_probe *probe);

/* Converts the probe's FF capability bits into the generic capability
 * view used by the FF bridge (M4, docs/ARCHITECTURE.md §5.5). Pure. */
void source_evdev_caps_from_probe(const struct evdev_probe *probe,
                                  struct source_ff_caps *out);

#endif /* VPAD_SOURCE_EVDEV_H */
