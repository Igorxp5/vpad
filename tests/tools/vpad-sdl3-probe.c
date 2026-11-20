/* vpad-sdl3-probe.c - headless SDL3 gamepad probe used by the test suite.
 *
 * This is the automated stand-in for Cemu/PCSX2 (both SDL3 SDL_Gamepad
 * consumers). It initializes only the gamepad subsystem: never video,
 * audio or windows, so it works without a desktop session.
 *
 * Commands:
 *   list [--json]
 *   info (--name NAME | --index N) [--json]
 *   watch [--name NAME] [--json] [--duration SECONDS]
 *         [--expect-changes N]
 *   rumble (--name NAME | --index N) ...
 *   assert [--count N] [--name NAME] [--guid GUID] [--vid HEX] [--pid HEX]
 *          [--version HEX] [--xbox-mapping] [--unique] [--timeout SEC]
 *          [--json]
 *
 * Exit codes:
 *   0   pass
 *   1   assertion failed
 *   2   usage error (validated before SDL init, so this path is testable
 *       even on machines without a usable gamepad environment)
 *   77  environment unavailable (SDL3 init or device access failed)
 */
#include <SDL3/SDL.h>

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <linux/input.h>

#define EXIT_PASS 0
#define EXIT_ASSERT 1
#define EXIT_USAGE 2
#define EXIT_ENV 77

#define MAX_GAMEPADS 128
#define GUID_STR_MAX 64
#define JSON_BUF_MAX 8192

struct gamepad_record {
    SDL_JoystickID id;   /* SDL3's gamepad ids are SDL_JoystickID */
    char name[128];
    /* Kernel (evdev) name read via EVIOCGNAME from SDL's device path:
     * SDL renames recognized pads (a 045e:028e uinput pad appears as
     * "Xbox 360 Controller"), so name filters match either name
     * (docs/RESEARCH.md §6). */
    char kname[128];
    char guid[GUID_STR_MAX];
    uint16_t vid;
    uint16_t pid;
    uint16_t version;
    char type[64];
    char path[256];
    uint32_t guid_index;   /* per-GUID ordinal, as used by Cemu identity */
    bool has_mapping;
};

struct assert_filter {
    bool has_count;
    uint32_t count;
    const char *name;
    const char *guid;
    bool has_vid;
    uint16_t vid;
    bool has_pid;
    uint16_t pid;
    bool has_version;
    uint16_t version;
    bool xbox_mapping;
    bool unique;
};

static void usage(FILE *out)
{
    fprintf(out,
            "usage: vpad-sdl3-probe <command> [options]\n"
            "\n"
            "commands:\n"
            "  list [--json]\n"
            "  info (--name NAME | --index N) [--json]\n"
            "  watch [--name NAME] [--json] [--duration SECONDS]\n"
            "        [--expect-changes N]     observe button/axis changes\n"
            "  rumble (--name NAME | --index N) [--strong V] [--weak V]\n"
            "         [--duration MS]        upload+play a rumble effect\n"
            "  assert [--count N] [--name NAME] [--guid GUID] [--vid HEX]\n"
            "         [--pid HEX] [--version HEX] [--xbox-mapping] [--unique]\n"
            "         [--timeout SEC] [--json]\n"
            "\n"
            "exit codes: 0 pass, 1 assertion failed, 2 usage error,\n"
            "77 environment unavailable\n");
}

/* Strict non-negative integer parse. Returns 0 on success. */
static int parse_u32_strict(const char *text, int base, uint32_t *out)
{
    if (text == NULL || *text == '\0') {
        return -1;
    }
    char *end = NULL;
    errno = 0;
    unsigned long v = strtoul(text, &end, base);
    if (errno != 0 || end == text || *end != '\0' ||
        v > (unsigned long)UINT32_MAX) {
        return -1;
    }
    *out = (uint32_t)v;
    return 0;
}

/* Escape a string for JSON output. */
static void json_escape(const char *src, char *dst, size_t dst_size)
{
    size_t o = 0;
    if (dst_size == 0) {
        return;
    }
    for (const unsigned char *p = (const unsigned char *)src;
         *p != '\0' && o + 2 < dst_size; p++) {
        char c = (char)*p;
        if (c == '"' || c == '\\') {
            dst[o++] = '\\';
            dst[o++] = c;
        } else if ((unsigned char)c < 0x20u) {
            o += (size_t)snprintf(dst + o, dst_size - o, "\\u%04x",
                                  (unsigned)c);
        } else {
            dst[o++] = c;
        }
    }
    dst[o] = '\0';
}

static void print_record_text(const struct gamepad_record *r, FILE *out)
{
    fprintf(out,
            "id=%" PRId32 " name=\"%s\" kname=\"%s\" guid=%s vid=0x%04x "
            "pid=0x%04x version=0x%04x type=%s guid_index=%u mapping=%s "
            "path=\"%s\"\n",
            r->id, r->name, r->kname, r->guid, r->vid, r->pid, r->version,
            r->type, r->guid_index, r->has_mapping ? "yes" : "no", r->path);
}

static void print_record_json(const struct gamepad_record *r, FILE *out,
                              bool comma)
{
    char esc_name[512], esc_guid[GUID_STR_MAX * 2], esc_path[1024];
    char esc_kname[512];
    json_escape(r->name, esc_name, sizeof(esc_name));
    json_escape(r->kname, esc_kname, sizeof(esc_kname));
    json_escape(r->guid, esc_guid, sizeof(esc_guid));
    json_escape(r->path, esc_path, sizeof(esc_path));
    fprintf(out,
            "%s    {\"id\": %" PRId32 ", \"name\": \"%s\", \"kname\": \"%s\","
            " \"guid\": \"%s\","
            " \"vid\": %u, \"pid\": %u, \"version\": %u,"
            " \"type\": \"%s\", \"guid_index\": %u, \"mapping\": %s,"
            " \"path\": \"%s\"}",
            comma ? ",\n" : "", r->id, esc_name, esc_kname, esc_guid,
            (unsigned)r->vid, (unsigned)r->pid, (unsigned)r->version, r->type,
            r->guid_index, r->has_mapping ? "true" : "false", esc_path);
}

/* Enumerate SDL gamepads into records. Returns count, or -1 on SDL error
 * (caller exits 77). */
static int enumerate(struct gamepad_record *recs, char *sdl_error,
                     size_t err_size)
{
    int count = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&count);
    if (ids == NULL) {
        if (count == 0) {
            return 0;
        }
        snprintf(sdl_error, err_size, "SDL_GetGamepads: %s", SDL_GetError());
        return -1;
    }

    int n = (count < MAX_GAMEPADS) ? count : MAX_GAMEPADS;
    for (int i = 0; i < n; i++) {
        struct gamepad_record *r = &recs[i];
        memset(r, 0, sizeof(*r));
        r->id = ids[i];

        const char *name = SDL_GetGamepadNameForID(ids[i]);
        snprintf(r->name, sizeof(r->name), "%s", name != NULL ? name : "");

        SDL_GUID g = SDL_GetGamepadGUIDForID(ids[i]);
        SDL_GUIDToString(g, r->guid, (int32_t)sizeof(r->guid));

        r->vid = SDL_GetGamepadVendorForID(ids[i]);
        r->pid = SDL_GetGamepadProductForID(ids[i]);
        r->version = SDL_GetGamepadProductVersionForID(ids[i]);

        SDL_GamepadType type = SDL_GetGamepadTypeForID(ids[i]);
        const char *type_name = SDL_GetGamepadStringForType(type);
        snprintf(r->type, sizeof(r->type), "%s",
                 type_name != NULL ? type_name : "unknown");

        const char *path = SDL_GetGamepadPathForID(ids[i]);
        snprintf(r->path, sizeof(r->path), "%s", path != NULL ? path : "");

        /* Kernel-side name: SDL renames devices of recognized types,
         * but the evdev node keeps the daemon's own name. */
        if (r->path[0] != '\0') {
            int fd = open(r->path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            if (fd >= 0) {
                if (ioctl(fd, EVIOCGNAME(sizeof(r->kname)), r->kname) < 0) {
                    r->kname[0] = '\0';
                }
                close(fd);
            }
        }

        char *mapping = SDL_GetGamepadMappingForID(ids[i]);
        r->has_mapping = mapping != NULL;
        if (mapping != NULL) {
            SDL_free(mapping);
        }
    }
    SDL_free(ids);

    /* Per-GUID ordinal (Cemu's guid_index): count earlier duplicates. */
    for (int i = 0; i < n; i++) {
        uint32_t ordinal = 0;
        for (int j = 0; j < i; j++) {
            if (strcmp(recs[j].guid, recs[i].guid) == 0) {
                ordinal++;
            }
        }
        recs[i].guid_index = ordinal;
    }
    return n;
}

static void print_list(const struct gamepad_record *recs, int n, bool json,
                       FILE *out)
{
    if (json) {
        fprintf(out, "{\"gamepads\": [\n");
        for (int i = 0; i < n; i++) {
            print_record_json(&recs[i], out, i > 0);
        }
        fprintf(out, "\n]}\n");
    } else {
        fprintf(out, "gamepads: %d\n", n);
        for (int i = 0; i < n; i++) {
            print_record_text(&recs[i], out);
        }
    }
}

/* Does a record satisfy the identity part of the filter? The name filter
 * matches SDL's (possibly renamed) name or the kernel evdev name. */
static bool record_matches(const struct gamepad_record *r,
                           const struct assert_filter *f)
{
    if (f->name != NULL && strcmp(r->name, f->name) != 0 &&
        strcmp(r->kname, f->name) != 0) {
        return false;
    }
    if (f->guid != NULL && SDL_strcasecmp(r->guid, f->guid) != 0) {
        return false;
    }
    if (f->has_vid && r->vid != f->vid) {
        return false;
    }
    if (f->has_pid && r->pid != f->pid) {
        return false;
    }
    if (f->has_version && r->version != f->version) {
        return false;
    }
    return true;
}

/* Evaluate all requested assertions. Prints one line per failed check.
 * Returns true when every requested check passes. */
static bool evaluate_asserts(const struct gamepad_record *recs, int n,
                             const struct assert_filter *f, FILE *out)
{
    bool ok = true;
    int matches = 0;
    for (int i = 0; i < n; i++) {
        if (record_matches(&recs[i], f)) {
            matches++;
        }
    }

    if (f->has_count && (uint32_t)n != f->count) {
        fprintf(out, "assert failed: gamepad count is %d, expected %u\n", n,
                f->count);
        ok = false;
    }
    if ((f->name != NULL || f->guid != NULL || f->has_vid || f->has_pid ||
         f->has_version) && matches == 0) {
        fprintf(out, "assert failed: no gamepad matches the identity filter\n");
        ok = false;
    }
    if (f->unique) {
        for (int i = 0; i < n && ok; i++) {
            for (int j = i + 1; j < n; j++) {
                if (strcmp(recs[i].guid, recs[j].guid) == 0) {
                    fprintf(out,
                            "assert failed: GUID %s is not unique "
                            "(gamepads %d and %d)\n",
                            recs[i].guid, i, j);
                    ok = false;
                    break;
                }
            }
        }
    }
    if (f->xbox_mapping) {
        /* Heuristic for the standard SDL Xbox 360 mapping: the mapping
         * string must place A on button 0 and X on button 2. */
        for (int i = 0; i < n; i++) {
            if (!record_matches(&recs[i], f)) {
                continue;
            }
            char *mapping = SDL_GetGamepadMappingForID(recs[i].id);
            if (mapping == NULL || strstr(mapping, "a:b0") == NULL ||
                strstr(mapping, "x:b2") == NULL) {
                fprintf(out,
                        "assert failed: gamepad '%s' does not use the "
                        "standard Xbox mapping\n", recs[i].name);
                ok = false;
            }
            if (mapping != NULL) {
                SDL_free(mapping);
            }
        }
    }
    return ok;
}

static void print_assert_json(const struct gamepad_record *recs, int n,
                              bool passed, FILE *out)
{
    fprintf(out, "{\n  \"passed\": %s,\n  \"count\": %d,\n  \"gamepads\": [\n",
            passed ? "true" : "false", n);
    for (int i = 0; i < n; i++) {
        print_record_json(&recs[i], out, i > 0);
    }
    fprintf(out, "\n  ]\n}\n");
}

/* --- commands --------------------------------------------------------------- */

static int cmd_list(bool json)
{
    struct gamepad_record recs[MAX_GAMEPADS];
    char err[256];
    int n = enumerate(recs, err, sizeof(err));
    if (n < 0) {
        fprintf(stderr, "probe: %s\n", err);
        return EXIT_ENV;
    }
    print_list(recs, n, json, stdout);
    return EXIT_PASS;
}

static int cmd_info(const char *name, bool has_index, uint32_t index,
                    bool json)
{
    struct gamepad_record recs[MAX_GAMEPADS];
    char err[256];
    int n = enumerate(recs, err, sizeof(err));
    if (n < 0) {
        fprintf(stderr, "probe: %s\n", err);
        return EXIT_ENV;
    }
    const struct gamepad_record *found = NULL;
    if (has_index) {
        if (index < (uint32_t)n) {
            found = &recs[(int)index];
        }
    } else {
        for (int i = 0; i < n; i++) {
            if (strcmp(recs[i].name, name) == 0 ||
                strcmp(recs[i].kname, name) == 0) {
                found = &recs[i];
                break;
            }
        }
    }
    if (found == NULL) {
        fprintf(stderr, "probe: no such gamepad\n");
        return EXIT_ASSERT;
    }
    if (json) {
        fprintf(stdout, "[\n");
        print_record_json(found, stdout, false);
        fprintf(stdout, "\n]\n");
    } else {
        print_record_text(found, stdout);
    }
    return EXIT_PASS;
}

static int cmd_assert(const struct assert_filter *f, uint32_t timeout_s,
                      bool json)
{
    struct gamepad_record recs[MAX_GAMEPADS];
    char err[256];
    Uint64 deadline = SDL_GetTicks() + ((Uint64)timeout_s * 1000u);
    for (;;) {
        int n = enumerate(recs, err, sizeof(err));
        if (n < 0) {
            fprintf(stderr, "probe: %s\n", err);
            return EXIT_ENV;
        }
        bool ok = evaluate_asserts(recs, n, f, stderr);
        if (ok) {
            if (json) {
                print_assert_json(recs, n, true, stdout);
            }
            return EXIT_PASS;
        }
        if (SDL_GetTicks() >= deadline) {
            if (json) {
                print_assert_json(recs, n, false, stdout);
            }
            return EXIT_ASSERT;
        }
        SDL_Delay(100);
    }
}

/* --- watch: observe forwarded changes through SDL ---------------------------- */

#define MAX_WATCH_CHANGES 512

struct watch_change {
    Uint64 t_ms;
    char kind[8];                    /* "button" | "axis" | "removed" */
    int index;
    int32_t value;
};

static int cmd_watch(const char *name, uint32_t duration_s,
                     bool has_expect, uint32_t expect, bool json)
{
    struct gamepad_record recs[MAX_GAMEPADS];
    char err[256];
    int n = enumerate(recs, err, sizeof(err));
    if (n < 0) {
        fprintf(stderr, "probe: %s\n", err);
        return EXIT_ENV;
    }

    const struct gamepad_record *target = NULL;
    if (name != NULL) {
        for (int i = 0; i < n; i++) {
            if (strcmp(recs[i].name, name) == 0 ||
                strcmp(recs[i].kname, name) == 0) {
                target = &recs[i];
                break;
            }
        }
    } else if (n > 0) {
        target = &recs[0];
    }
    if (target == NULL) {
        fprintf(stderr, "probe: no gamepad to watch\n");
        return EXIT_ASSERT;
    }

    SDL_Gamepad *pad = SDL_OpenGamepad(target->id);
    if (pad == NULL) {
        fprintf(stderr, "probe: opening gamepad '%s' failed: %s\n",
                target->name, SDL_GetError());
        return EXIT_ENV;
    }

    struct watch_change changes[MAX_WATCH_CHANGES];
    memset(changes, 0, sizeof(changes));
    int count = 0;

    Uint64 t0 = SDL_GetTicks();
    Uint64 deadline = t0 + ((Uint64)duration_s * 1000u);
    bool removed = false;

    while (SDL_GetTicks() < deadline && !removed) {
        SDL_Event ev;
        if (!SDL_PollEvent(&ev)) {
            SDL_Delay(10);
            continue;
        }
        if (ev.type != SDL_EVENT_GAMEPAD_BUTTON_DOWN &&
            ev.type != SDL_EVENT_GAMEPAD_BUTTON_UP &&
            ev.type != SDL_EVENT_GAMEPAD_AXIS_MOTION &&
            ev.type != SDL_EVENT_GAMEPAD_REMOVED) {
            continue;
        }
        /* button/axis/device events share 'which' at the same offset */
        if (ev.gbutton.which != target->id) {
            continue;
        }
        if (count >= MAX_WATCH_CHANGES) {
            continue;
        }
        struct watch_change *c = &changes[count];
        c->t_ms = SDL_GetTicks() - t0;
        if (ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN ||
            ev.type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
            snprintf(c->kind, sizeof(c->kind), "button");
            c->index = (int)ev.gbutton.button;
            c->value = (ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) ? 1 : 0;
        } else if (ev.type == SDL_EVENT_GAMEPAD_AXIS_MOTION) {
            snprintf(c->kind, sizeof(c->kind), "axis");
            c->index = (int)ev.gaxis.axis;
            c->value = ev.gaxis.value;
        } else {
            snprintf(c->kind, sizeof(c->kind), "removed");
            c->index = -1;
            c->value = 0;
            removed = true;
        }
        count++;
    }
    SDL_CloseGamepad(pad);

    Uint64 elapsed = SDL_GetTicks() - t0;
    bool ok = !has_expect || (uint32_t)count >= expect;

    if (json) {
        char esc_name[512];
        json_escape(target->name, esc_name, sizeof(esc_name));
        printf("{\n  \"watched\": {\"name\": \"%s\", \"id\": %" PRId32 "},\n",
               esc_name, target->id);
        printf("  \"duration_ms\": %" PRIu64 ",\n  \"change_count\": %d,\n",
               elapsed, count);
        printf("  \"changes\": [\n");
        for (int i = 0; i < count; i++) {
            printf("%s    {\"t_ms\": %" PRIu64 ", \"kind\": \"%s\","
                   " \"index\": %d, \"value\": %" PRId32 "}",
                   i > 0 ? ",\n" : "", changes[i].t_ms, changes[i].kind,
                   changes[i].index, changes[i].value);
        }
        printf("\n  ]\n}\n");
    } else {
        printf("watching '%s' for %" PRIu64 " ms: %d change(s)\n",
               target->name, elapsed, count);
        for (int i = 0; i < count; i++) {
            printf("  t=%" PRIu64 "ms %s %d -> %" PRId32 "\n",
                   changes[i].t_ms, changes[i].kind, changes[i].index,
                   changes[i].value);
        }
    }
    if (!ok) {
        fprintf(stderr,
                "probe: observed %d change(s), expected at least %u\n",
                count, expect);
        return EXIT_ASSERT;
    }
    return EXIT_PASS;
}

/* --- rumble: upload + play a rumble effect through SDL ------------------------
 * Exercises the daemon's FF bridge end to end: SDL uploads a FF_RUMBLE
 * effect to the virtual pad's evdev node, the daemon answers the
 * UI_FF_UPLOAD and translates it for the bound source (or accepts and
 * discards it when no source is bound). A pad whose uploads are never
 * serviced would block SDL here forever, so this is the automated
 * stand-in for "the game vibrates". */

/* Kernel evdev name for an open joystick's path ('' when unavailable):
 * SDL renames recognized pads, so --name must also match this. */
static void joystick_kname(SDL_Joystick *j, char *out, size_t out_size)
{
    out[0] = '\0';
    const char *path = SDL_GetJoystickPath(j);
    if (path == NULL || path[0] == '\0') {
        return;
    }
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        return;
    }
    if (ioctl(fd, EVIOCGNAME(out_size), out) < 0) {
        out[0] = '\0';
    }
    close(fd);
}

static int cmd_rumble(const char *name, bool has_index, uint32_t index,
                      uint32_t strong, uint32_t weak, uint32_t duration_ms,
                      bool json)
{
    int count = 0;
    SDL_JoystickID *ids = SDL_GetJoysticks(&count);
    if (ids == NULL) {
        fprintf(stderr, "probe: SDL_GetJoysticks: %s\n", SDL_GetError());
        return EXIT_ENV;
    }

    SDL_Joystick *target = NULL;
    char target_name[128] = "";
    for (int i = 0; i < count && target == NULL; i++) {
        if (has_index && (uint32_t)i != index) {
            continue;
        }
        SDL_Joystick *j = SDL_OpenJoystick(ids[i]);
        if (j == NULL) {
            continue;
        }
        const char *jname = SDL_GetJoystickName(j);
        bool name_ok = (jname != NULL && strcmp(jname, name) == 0);
        char kname[128];
        if (!has_index && !name_ok) {
            joystick_kname(j, kname, sizeof(kname));
            name_ok = (kname[0] != '\0' && strcmp(kname, name) == 0);
        }
        if (!has_index && !name_ok) {
            SDL_CloseJoystick(j);
            continue;
        }
        snprintf(target_name, sizeof(target_name), "%s",
                 (jname != NULL) ? jname : "(unnamed)");
        target = j;
    }
    if (target == NULL) {
        fprintf(stderr, "probe: no joystick matched for rumble\n");
        return EXIT_ASSERT;
    }

    /* SDL applies queued rumble requests during device updates. */
    SDL_UpdateJoysticks();

    bool ok = SDL_RumbleJoystick(target, (Uint16)strong, (Uint16)weak,
                                 (Uint32)duration_ms);
    SDL_UpdateJoysticks();
    char sdl_err[256] = "";
    if (!ok) {
        snprintf(sdl_err, sizeof(sdl_err), "%s", SDL_GetError());
    }

    /* Let the effect run to its natural end before closing the device:
     * closing releases the effect through the kernel (and the daemon's
     * bridge never sees it owned by us). */
    SDL_Delay(duration_ms);
    SDL_UpdateJoysticks();
    SDL_CloseJoystick(target);

    if (json) {
        char esc_name[512];
        json_escape(target_name, esc_name, sizeof(esc_name));
        printf("{\"rumble\": {\"name\": \"%s\", \"ok\": %s,"
               " \"strong\": %u, \"weak\": %u, \"duration_ms\": %u}",
               esc_name, ok ? "true" : "false", strong, weak, duration_ms);
        if (!ok) {
            char esc_err[512];
            json_escape(sdl_err, esc_err, sizeof(esc_err));
            printf(", \"error\": \"%s\"", esc_err);
        }
        printf("}\n");
    } else {
        printf("rumble on '%s': strong=%u weak=%u for %u ms: %s\n",
               target_name, strong, weak, duration_ms,
               ok ? "ok" : sdl_err);
    }
    return ok ? EXIT_PASS : EXIT_ASSERT;
}

/* --- argument parsing (before any SDL call, so usage errors always
 * return 2 even on machines without SDL3 device access) ------------------- */

int main(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "--help") == 0 ||
        strcmp(argv[1], "-h") == 0) {
        usage(stderr);
        return (argc < 2) ? EXIT_USAGE : EXIT_PASS;
    }

    const char *cmd = argv[1];
    bool json = false;
    const char *name = NULL;
    const char *guid = NULL;
    bool has_index = false;
    uint32_t index = 0;
    bool has_count = false;
    uint32_t count = 0;
    bool has_vid = false, has_pid = false, has_version = false;
    uint32_t vid = 0, pid = 0, version = 0;
    bool xbox = false, unique = false;
    uint32_t timeout_s = 0;
    uint32_t duration = 0;
    bool has_expect = false;
    uint32_t expect_changes = 0;
    uint32_t strong = 0, weak = 0;

    for (int i = 2; i < argc; i++) {
        const char *arg = argv[i];
        /* Flag options (no value) come first. */
        if (strcmp(arg, "--json") == 0) {
            json = true;
            continue;
        }
        if (strcmp(arg, "--xbox-mapping") == 0) {
            xbox = true;
            continue;
        }
        if (strcmp(arg, "--unique") == 0) {
            unique = true;
            continue;
        }
        const char *value = (i + 1 < argc) ? argv[i + 1] : NULL;
        if (value == NULL) {
            fprintf(stderr, "probe: %s requires a value\n", arg);
            usage(stderr);
            return EXIT_USAGE;
        }
        if (strcmp(arg, "--name") == 0) {
            name = value;
        } else if (strcmp(arg, "--guid") == 0) {
            guid = value;
        } else if (strcmp(arg, "--index") == 0) {
            if (parse_u32_strict(value, 10, &index) != 0) {
                fprintf(stderr, "probe: invalid --index '%s'\n", value);
                return EXIT_USAGE;
            }
            has_index = true;
        } else if (strcmp(arg, "--count") == 0) {
            if (parse_u32_strict(value, 10, &count) != 0) {
                fprintf(stderr, "probe: invalid --count '%s'\n", value);
                return EXIT_USAGE;
            }
            has_count = true;
        } else if (strcmp(arg, "--vid") == 0) {
            if (parse_u32_strict(value, 0, &vid) != 0) {
                fprintf(stderr, "probe: invalid --vid '%s'\n", value);
                return EXIT_USAGE;
            }
            has_vid = true;
        } else if (strcmp(arg, "--pid") == 0) {
            if (parse_u32_strict(value, 0, &pid) != 0) {
                fprintf(stderr, "probe: invalid --pid '%s'\n", value);
                return EXIT_USAGE;
            }
            has_pid = true;
        } else if (strcmp(arg, "--version") == 0) {
            if (parse_u32_strict(value, 0, &version) != 0) {
                fprintf(stderr, "probe: invalid --version '%s'\n", value);
                return EXIT_USAGE;
            }
            has_version = true;
        } else if (strcmp(arg, "--timeout") == 0) {
            if (parse_u32_strict(value, 10, &timeout_s) != 0) {
                fprintf(stderr, "probe: invalid --timeout '%s'\n", value);
                return EXIT_USAGE;
            }
        } else if (strcmp(arg, "--duration") == 0) {
            if (parse_u32_strict(value, 10, &duration) != 0) {
                fprintf(stderr, "probe: invalid --duration '%s'\n", value);
                return EXIT_USAGE;
            }
        } else if (strcmp(arg, "--expect-changes") == 0) {
            if (parse_u32_strict(value, 10, &expect_changes) != 0) {
                fprintf(stderr, "probe: invalid --expect-changes '%s'\n",
                        value);
                return EXIT_USAGE;
            }
            has_expect = true;
        } else if (strcmp(arg, "--strong") == 0) {
            if (parse_u32_strict(value, 10, &strong) != 0) {
                fprintf(stderr, "probe: invalid --strong '%s'\n", value);
                return EXIT_USAGE;
            }
        } else if (strcmp(arg, "--weak") == 0) {
            if (parse_u32_strict(value, 10, &weak) != 0) {
                fprintf(stderr, "probe: invalid --weak '%s'\n", value);
                return EXIT_USAGE;
            }
        } else {
            fprintf(stderr, "probe: unknown option '%s'\n", arg);
            usage(stderr);
            return EXIT_USAGE;
        }
        i++;
    }

    (void)has_index;                         /* watch/info use it above */

    if (strcmp(cmd, "list") == 0) {
        if (!SDL_Init(SDL_INIT_GAMEPAD)) {
            fprintf(stderr, "probe: SDL3 gamepad init failed: %s\n",
                    SDL_GetError());
            return EXIT_ENV;
        }
        int rc = cmd_list(json);
        SDL_Quit();
        return rc;
    }

    if (strcmp(cmd, "info") == 0) {
        if (name == NULL && !has_index) {
            fprintf(stderr, "probe: info needs --name or --index\n");
            usage(stderr);
            return EXIT_USAGE;
        }
        if (!SDL_Init(SDL_INIT_GAMEPAD)) {
            fprintf(stderr, "probe: SDL3 gamepad init failed: %s\n",
                    SDL_GetError());
            return EXIT_ENV;
        }
        int rc = cmd_info(name, has_index, index, json);
        SDL_Quit();
        return rc;
    }

    if (strcmp(cmd, "assert") == 0) {
        if (!has_count && name == NULL && guid == NULL && !has_vid &&
            !has_pid && !has_version && !xbox && !unique) {
            fprintf(stderr, "probe: assert needs at least one check\n");
            usage(stderr);
            return EXIT_USAGE;
        }
        struct assert_filter f;
        memset(&f, 0, sizeof(f));
        f.has_count = has_count;
        f.count = count;
        f.name = name;
        f.guid = guid;
        f.has_vid = has_vid;
        f.vid = (uint16_t)vid;
        f.has_pid = has_pid;
        f.pid = (uint16_t)pid;
        f.has_version = has_version;
        f.version = (uint16_t)version;
        f.xbox_mapping = xbox;
        f.unique = unique;
        if (vid > 0xffffu || pid > 0xffffu || version > 0xffffu) {
            fprintf(stderr, "probe: --vid/--pid/--version must fit in 16 bits\n");
            return EXIT_USAGE;
        }
        if (!SDL_Init(SDL_INIT_GAMEPAD)) {
            fprintf(stderr, "probe: SDL3 gamepad init failed: %s\n",
                    SDL_GetError());
            return EXIT_ENV;
        }
        int rc = cmd_assert(&f, timeout_s, json);
        SDL_Quit();
        return rc;
    }

    if (strcmp(cmd, "watch") == 0) {
        if (duration == 0u) {
            duration = 5u;                   /* default watch window */
        }
        if (!SDL_Init(SDL_INIT_GAMEPAD)) {
            fprintf(stderr, "probe: SDL3 gamepad init failed: %s\n",
                    SDL_GetError());
            return EXIT_ENV;
        }
        int rc = cmd_watch(name, duration, has_expect, expect_changes, json);
        SDL_Quit();
        return rc;
    }

    if (strcmp(cmd, "rumble") == 0) {
        if (name == NULL && !has_index) {
            fprintf(stderr, "probe: rumble needs --name or --index\n");
            usage(stderr);
            return EXIT_USAGE;
        }
        if (strong > 0xffffu || weak > 0xffffu) {
            fprintf(stderr, "probe: --strong/--weak must fit in 16 bits\n");
            return EXIT_USAGE;
        }
        if (duration == 0u) {
            duration = 500u;                   /* default rumble window, ms */
        }
        if (!SDL_Init(SDL_INIT_GAMEPAD)) {
            fprintf(stderr, "probe: SDL3 gamepad init failed: %s\n",
                    SDL_GetError());
            return EXIT_ENV;
        }
        int rc = cmd_rumble(name, has_index, index, strong, weak, duration,
                            json);
        SDL_Quit();
        return rc;
    }

    fprintf(stderr, "probe: unknown command '%s'\n", cmd);
    usage(stderr);
    return EXIT_USAGE;
}
