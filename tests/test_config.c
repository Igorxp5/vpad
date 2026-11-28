/* test_config.c - config module: defaults, INI parsing, error reporting,
 * path precedence. Deterministic: uses fresh temp dirs and explicit env. */
#include "config/config.h"
#include "core/log.h"
#include "test.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <linux/input.h>

/* --- deterministic temp-dir fixtures -------------------------------------- */

static char t_base[64] = "";

static int ensure_base(void)
{
    if (t_base[0] != '\0') {
        return 0;
    }
    char tmpl[] = "/tmp/opencode/vpad-unit-XXXXXX";
    if (access("/tmp/opencode", X_OK) != 0) {
        strcpy(tmpl, "/tmp/vpad-unit-XXXXXX");
    }
    if (mkdtemp(tmpl) == NULL) {
        return -1;
    }
    snprintf(t_base, sizeof(t_base), "%s", tmpl);
    return 0;
}

static int make_dir(const char *rel)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", t_base, rel);
    if (mkdir(path, 0700) != 0 && errno != EEXIST) {
        return -1;
    }
    return 0;
}

static const char *write_file(const char *rel, const char *contents)
{
    /* Rotating buffer pool: callers keep returned paths alive across
     * several write_file() calls. */
#define PATH_POOL 16
    static char pool[PATH_POOL][512];
    static unsigned next;
    char *path = pool[next++ % PATH_POOL];
#undef PATH_POOL
    snprintf(path, 512, "%s/%s", t_base, rel);
    FILE *f = fopen(path, "w");
    if (f == NULL) {
        return NULL;
    }
    fputs(contents, f);
    if (fclose(f) != 0) {
        return NULL;
    }
    return path;
}

struct saved_env {
    char home[512];
    char xdg[512];
    bool had_vpads;
    char vpads[512];
};

static void env_snapshot(struct saved_env *s)
{
    const char *v;
    v = getenv("HOME");
    snprintf(s->home, sizeof(s->home), "%s", v != NULL ? v : "");
    v = getenv("XDG_CONFIG_HOME");
    snprintf(s->xdg, sizeof(s->xdg), "%s", v != NULL ? v : "");
    v = getenv("VPAD_CONFIG");
    s->had_vpads = v != NULL;
    snprintf(s->vpads, sizeof(s->vpads), "%s", (v != NULL) ? v : "");
}

static void env_restore(const struct saved_env *s)
{
    if (s->home[0] != '\0') {
        setenv("HOME", s->home, 1);
    } else {
        unsetenv("HOME");
    }
    if (s->xdg[0] != '\0') {
        setenv("XDG_CONFIG_HOME", s->xdg, 1);
    } else {
        unsetenv("XDG_CONFIG_HOME");
    }
    if (s->had_vpads) {
        setenv("VPAD_CONFIG", s->vpads, 1);
    } else {
        unsetenv("VPAD_CONFIG");
    }
}

/* Sandbox HOME/XDG into temp dirs; VPAD_CONFIG cleared. */
static int env_sandbox(const char *home_rel, const char *xdg_rel)
{
    if (make_dir(home_rel) != 0 || make_dir(xdg_rel) != 0) {
        return -1;
    }
    char home[512], xdg[512];
    snprintf(home, sizeof(home), "%s/%s", t_base, home_rel);
    snprintf(xdg, sizeof(xdg), "%s/%s", t_base, xdg_rel);
    if (setenv("HOME", home, 1) != 0 || setenv("XDG_CONFIG_HOME", xdg, 1) != 0 ||
        unsetenv("VPAD_CONFIG") != 0) {
        return -1;
    }
    return 0;
}

/* --- parsing: success path ------------------------------------------------- */

static int test_defaults(void)
{
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    EXPECT_EQ_INT(cfg.slots, 1u);
    EXPECT_EQ_INT(cfg.log_level, VPAD_LOG_INFO);
    EXPECT_EQ_INT(cfg.grab_failed, VPAD_GRAB_FAILED_SKIP);
    EXPECT_EQ_INT(cfg.from_file, false);
    EXPECT_EQ_INT(cfg.path[0], '\0');
    EXPECT_EQ_INT(cfg.warnings, 0u);
    EXPECT(strcmp(cfg.slot[0].profile, "auto") == 0);
    EXPECT_EQ_INT(cfg.slot[0].defined, false);
    EXPECT_EQ_INT(cfg.n_profiles, 0u);
    return 0;
}

static int test_parse_valid(void)
{
    if (ensure_base() != 0) {
        SKIP("cannot create temp dir");
    }
    const char *path = write_file("valid.ini",
        "# comment\n"
        "; another comment\n"
        "[general]\n"
        "slots = 2\n"
        "log_level = debug\n"
        "\n"
        "[slot1]\n"
        "bind = first-free\n"
        "profile = auto\n"
        "\n"
        "[slot2]\n"
        "profile = xbox360\n"
        "\n"
        "[profile:xbox360]\n"
        "match = vidpid:045e:028e\n"
        "a = BTN_SOUTH\n"
        "left_x = ABS_X\n"
        "left_x_invert = true\n"
        "\n"
        "[device \"uniq:aa:bb:cc:dd:ee:ff\"]\n"
        "slot = 2\n"
        "profile = xbox360\n");
    EXPECT(path != NULL);

    struct vpad_config cfg;
    config_set_defaults(&cfg);
    struct vpad_config_error err;
    int rc = config_load_file(&cfg, path, false, &err);
    EXPECT_EQ_INT(rc, 0);
    EXPECT_EQ_INT(cfg.slots, 2u);
    EXPECT_EQ_INT(cfg.log_level, VPAD_LOG_DEBUG);
    EXPECT_EQ_INT(cfg.from_file, true);
    EXPECT_EQ_INT(cfg.slot[0].defined, true);
    EXPECT_EQ_INT(cfg.slot[1].defined, true);
    EXPECT(strcmp(cfg.slot[1].profile, "xbox360") == 0);
    EXPECT_EQ_INT(cfg.n_profiles, 1u);
    EXPECT(strcmp(cfg.profile[0].name, "xbox360") == 0);
    EXPECT_EQ_INT(cfg.profile[0].n_match, 1u);
    EXPECT_EQ_INT(cfg.profile[0].match[0].scheme, VPAD_ID_SCHEME_VIDPID);
    EXPECT_EQ_INT(cfg.profile[0].match[0].vendor, 0x045eu);
    EXPECT_EQ_INT(cfg.profile[0].n_sources[VCTRL_A], 1u);
    EXPECT_EQ_INT(cfg.profile[0].sources[VCTRL_A][0].code, BTN_SOUTH);
    EXPECT_EQ_INT(cfg.profile[0].axis[0].invert, true);
    EXPECT_EQ_INT(cfg.n_devices, 1u);
    EXPECT_EQ_INT(cfg.device[0].id.scheme, VPAD_ID_SCHEME_UNIQ);
    EXPECT_EQ_INT(cfg.device[0].slot, 2u);
    EXPECT(strcmp(cfg.device[0].profile, "xbox360") == 0);
    EXPECT_EQ_INT(cfg.warnings, 0u);   /* device slot= is live since M5 */

    log_set_level(VPAD_LOG_INFO);
    return 0;
}

static int test_case_insensitive_keys(void)
{
    if (ensure_base() != 0) {
        SKIP("cannot create temp dir");
    }
    const char *path = write_file("case.ini",
        "[general]\n"
        "SLOTS = 3\n"
        "Log_Level = warn\n");
    EXPECT(path != NULL);
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    EXPECT_EQ_INT(config_load_file(&cfg, path, false, NULL), 0);
    EXPECT_EQ_INT(cfg.slots, 3u);
    EXPECT_EQ_INT(cfg.log_level, VPAD_LOG_WARN);
    return 0;
}

/* --- parsing: error paths --------------------------------------------------- */

static int test_malformed_reports_file_and_line(void)
{
    if (ensure_base() != 0) {
        SKIP("cannot create temp dir");
    }
    const char *path = write_file("bad.ini",
        "[general]\n"
        "slots = 1\n"
        "this line is not a key-value pair\n");
    EXPECT(path != NULL);
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    struct vpad_config_error err;
    int rc = config_load_file(&cfg, path, false, &err);
    EXPECT(rc < 0);
    EXPECT_EQ_INT(err.line, 3u);
    EXPECT(strcmp(err.file, path) == 0);
    EXPECT(strlen(err.message) > 0u);
    return 0;
}

static int test_invalid_values(void)
{
    if (ensure_base() != 0) {
        SKIP("cannot create temp dir");
    }
    struct vpad_config cfg;
    struct vpad_config_error err;

    const char *p1 = write_file("slots_text.ini", "[general]\nslots = abc\n");
    EXPECT(p1 != NULL);
    config_set_defaults(&cfg);
    EXPECT(config_load_file(&cfg, p1, false, &err) < 0);
    EXPECT_EQ_INT(err.line, 2u);
    EXPECT(strstr(err.message, "slots") != NULL);

    const char *p2 = write_file("slots_zero.ini", "[general]\nslots = 0\n");
    EXPECT(p2 != NULL);
    config_set_defaults(&cfg);
    EXPECT(config_load_file(&cfg, p2, false, &err) < 0);

    const char *p3 = write_file("slots_huge.ini", "[general]\nslots = 99999\n");
    EXPECT(p3 != NULL);
    config_set_defaults(&cfg);
    EXPECT(config_load_file(&cfg, p3, false, &err) < 0);

    const char *p4 = write_file("loglevel.ini", "[general]\nlog_level = loud\n");
    EXPECT(p4 != NULL);
    config_set_defaults(&cfg);
    EXPECT(config_load_file(&cfg, p4, false, &err) < 0);
    EXPECT(strstr(err.message, "log_level") != NULL);

    const char *p5 = write_file("bind.ini", "[general]\nauto_bind = willy-nilly\n");
    EXPECT(p5 != NULL);
    config_set_defaults(&cfg);
    EXPECT(config_load_file(&cfg, p5, false, &err) < 0);
    EXPECT(strstr(err.message, "bind") != NULL);

    const char *p6 = write_file("grab.ini", "[general]\ngrab_failed = maybe\n");
    EXPECT(p6 != NULL);
    config_set_defaults(&cfg);
    EXPECT(config_load_file(&cfg, p6, false, &err) < 0);
    EXPECT(strstr(err.message, "grab_failed") != NULL);
    return 0;
}

/* --- grab_failed policy key -------------------------------------------------- */

static int test_grab_failed(void)
{
    if (ensure_base() != 0) {
        SKIP("cannot create temp dir");
    }
    const char *path = write_file("grabok.ini",
        "[general]\ngrab_failed = CONTINUE\n");
    EXPECT(path != NULL);
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    struct vpad_config_error err;
    EXPECT_EQ_INT(config_load_file(&cfg, path, false, &err), 0);
    EXPECT_EQ_INT(cfg.grab_failed, VPAD_GRAB_FAILED_CONTINUE);

    enum vpad_grab_failure pol = VPAD_GRAB_FAILED_SKIP;
    EXPECT_EQ_INT(config_grab_failure_from_string("skip", &pol), 0);
    EXPECT_EQ_INT(pol, VPAD_GRAB_FAILED_SKIP);
    EXPECT_EQ_INT(config_grab_failure_from_string("Continue", &pol), 0);
    EXPECT_EQ_INT(pol, VPAD_GRAB_FAILED_CONTINUE);
    EXPECT_EQ_INT(config_grab_failure_from_string("nope", &pol), -1);
    EXPECT_EQ_INT(config_grab_failure_from_string(NULL, &pol), -1);
    EXPECT_EQ_INT(config_grab_failure_from_string("skip", NULL), -1);
    EXPECT(strcmp(config_grab_failure_name(VPAD_GRAB_FAILED_SKIP), "skip") == 0);
    EXPECT(strcmp(config_grab_failure_name(VPAD_GRAB_FAILED_CONTINUE),
                  "continue") == 0);

    /* config_print shows the effective value (used by --check-config). */
    config_set_defaults(&cfg);
    char tmppath[512];
    snprintf(tmppath, sizeof(tmppath), "%s/print.ini", t_base);
    FILE *f = fopen(tmppath, "w");
    EXPECT(f != NULL);
    config_print(&cfg, f);
    if (fclose(f) != 0) {
        SKIP("print file close failed");
    }
    f = fopen(tmppath, "r");
    EXPECT(f != NULL);
    char buf[4096];
    size_t got = fread(buf, 1, sizeof(buf) - 1u, f);
    buf[got] = '\0';
    if (fclose(f) != 0) {
        SKIP("print file re-read failed");
    }
    EXPECT(strstr(buf, "grab_failed = skip\n") != NULL);
    return 0;
}

/* --- sink backend key (docs/ARCHITECTURE.md §5.6) --------------------------- */

static int test_sink_key(void)
{
    if (ensure_base() != 0) {
        SKIP("cannot create temp dir");
    }
    const char *path = write_file("sinkok.ini",
        "[general]\nsink = KERNEL\nsink_path = /tmp/vpad-ctl-unittest\n");
    EXPECT(path != NULL);
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    struct vpad_config_error err;
    EXPECT_EQ_INT(config_load_file(&cfg, path, false, &err), 0);
    EXPECT_EQ_INT(cfg.sink, VPAD_SINK_KERNEL);
    EXPECT(strcmp(cfg.sink_path, "/tmp/vpad-ctl-unittest") == 0);

    /* Default is uinput with no path override. */
    config_set_defaults(&cfg);
    EXPECT_EQ_INT(cfg.sink, VPAD_SINK_UINPUT);
    EXPECT(cfg.sink_path[0] == '\0');

    /* Invalid values are fatal with a clear message. */
    path = write_file("sinkbad.ini", "[general]\nsink = uhid\n");
    EXPECT(path != NULL);
    config_set_defaults(&cfg);
    EXPECT(config_load_file(&cfg, path, false, &err) != 0);
    EXPECT(strstr(err.message, "invalid value for 'sink'") != NULL);

    path = write_file("sinkpathrel.ini", "[general]\nsink_path = rel/node\n");
    EXPECT(path != NULL);
    config_set_defaults(&cfg);
    EXPECT(config_load_file(&cfg, path, false, &err) != 0);
    EXPECT(strstr(err.message, "invalid value for 'sink_path'") != NULL);

    enum vpad_sink_backend backend = VPAD_SINK_UINPUT;
    EXPECT_EQ_INT(config_sink_backend_from_string("kernel", &backend), 0);
    EXPECT_EQ_INT(backend, VPAD_SINK_KERNEL);
    EXPECT_EQ_INT(config_sink_backend_from_string("Uinput", &backend), 0);
    EXPECT_EQ_INT(backend, VPAD_SINK_UINPUT);
    EXPECT_EQ_INT(config_sink_backend_from_string("uhid", &backend), -1);
    EXPECT_EQ_INT(config_sink_backend_from_string(NULL, &backend), -1);
    EXPECT_EQ_INT(config_sink_backend_from_string("kernel", NULL), -1);
    EXPECT(strcmp(config_sink_backend_name(VPAD_SINK_UINPUT), "uinput") == 0);
    EXPECT(strcmp(config_sink_backend_name(VPAD_SINK_KERNEL), "kernel") == 0);

    /* config_print shows the effective value (used by --check-config). */
    config_set_defaults(&cfg);
    cfg.sink = VPAD_SINK_KERNEL;
    char tmppath[512];
    snprintf(tmppath, sizeof(tmppath), "%s/sinkprint.ini", t_base);
    FILE *f = fopen(tmppath, "w");
    EXPECT(f != NULL);
    config_print(&cfg, f);
    if (fclose(f) != 0) {
        SKIP("print file close failed");
    }
    f = fopen(tmppath, "r");
    EXPECT(f != NULL);
    char buf[4096];
    size_t got = fread(buf, 1, sizeof(buf) - 1u, f);
    buf[got] = '\0';
    if (fclose(f) != 0) {
        SKIP("print file re-read failed");
    }
    EXPECT(strstr(buf, "sink = kernel\n") != NULL);
    return 0;
}

/* --- query socket key (docs/ARCHITECTURE.md §4.6) --------------------------- */

static int test_socket_key(void)
{
    if (ensure_base() != 0) {
        SKIP("cannot create temp dir");
    }

    /* Defaults derive from XDG_RUNTIME_DIR. */
    setenv("XDG_RUNTIME_DIR", "/run/user/1000", 1);
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    EXPECT(strcmp(cfg.socket_path, "/run/user/1000/vpad/daemon.sock") == 0);
    EXPECT(!cfg.socket_disabled);

    unsetenv("XDG_RUNTIME_DIR");
    config_set_defaults(&cfg);
    EXPECT(strcmp(cfg.socket_path, "/run/vpad/daemon.sock") == 0);

    setenv("XDG_RUNTIME_DIR", "relative/path", 1);   /* XDG: must be absolute */
    config_set_defaults(&cfg);
    EXPECT(strcmp(cfg.socket_path, "/run/vpad/daemon.sock") == 0);
    unsetenv("XDG_RUNTIME_DIR");

    /* File override and disable. */
    const char *path = write_file("sockok.ini",
        "[general]\nsocket = /tmp/x/vpad.sock\n");
    EXPECT(path != NULL);
    config_set_defaults(&cfg);
    struct vpad_config_error err;
    EXPECT_EQ_INT(config_load_file(&cfg, path, false, &err), 0);
    EXPECT(strcmp(cfg.socket_path, "/tmp/x/vpad.sock") == 0);
    EXPECT(!cfg.socket_disabled);

    path = write_file("sockoff.ini", "[general]\nsocket = none\n");
    EXPECT(path != NULL);
    config_set_defaults(&cfg);
    EXPECT_EQ_INT(config_load_file(&cfg, path, false, &err), 0);
    EXPECT(cfg.socket_disabled);

    /* Error paths: relative path and AF_UNIX overflow are fatal. */
    path = write_file("sockrel.ini", "[general]\nsocket = rel/vpad.sock\n");
    EXPECT(path != NULL);
    config_set_defaults(&cfg);
    EXPECT(config_load_file(&cfg, path, false, &err) != 0);
    EXPECT(strstr(err.message, "absolute path") != NULL);

    char toolong[600];
    snprintf(toolong, sizeof(toolong), "[general]\nsocket = /%.*s\n",
             VPAD_SOCKET_PATH_MAX + 10,
             "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
             "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
             "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
             "aaaaaaaaaa");
    path = write_file("socklong.ini", toolong);
    EXPECT(path != NULL);
    config_set_defaults(&cfg);
    EXPECT(config_load_file(&cfg, path, false, &err) != 0);
    EXPECT(strstr(err.message, "too long") != NULL);

    /* config_print shows the effective value. */
    config_set_defaults(&cfg);
    char tmppath[512];
    snprintf(tmppath, sizeof(tmppath), "%s/sockprint.ini", t_base);
    FILE *f = fopen(tmppath, "w");
    EXPECT(f != NULL);
    config_print(&cfg, f);
    if (fclose(f) != 0) {
        SKIP("print file close failed");
    }
    f = fopen(tmppath, "r");
    EXPECT(f != NULL);
    char buf[4096];
    size_t got = fread(buf, 1, sizeof(buf) - 1u, f);
    buf[got] = '\0';
    if (fclose(f) != 0) {
        SKIP("print file re-read failed");
    }
    EXPECT(strstr(buf, "query socket = /run/vpad/daemon.sock\n") != NULL);
    return 0;
}

static int test_undefined_profile_reference(void)
{
    if (ensure_base() != 0) {
        SKIP("cannot create temp dir");
    }
    const char *path = write_file("ref.ini",
        "[general]\nslots = 1\n\n[slot1]\nprofile = nosuchprofile\n");
    EXPECT(path != NULL);
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    struct vpad_config_error err;
    EXPECT(config_load_file(&cfg, path, false, &err) < 0);
    EXPECT_EQ_INT(err.line, 5u);
    EXPECT(strstr(err.message, "nosuchprofile") != NULL);
    return 0;
}

static int test_slot_section_exceeds_slots(void)
{
    if (ensure_base() != 0) {
        SKIP("cannot create temp dir");
    }
    const char *path = write_file("exceed.ini",
        "[general]\nslots = 1\n\n[slot2]\nprofile = auto\n");
    EXPECT(path != NULL);
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    struct vpad_config_error err;
    EXPECT(config_load_file(&cfg, path, false, &err) < 0);
    EXPECT(strstr(err.message, "slot2") != NULL);
    return 0;
}

static int test_duplicate_slot_section(void)
{
    if (ensure_base() != 0) {
        SKIP("cannot create temp dir");
    }
    const char *path = write_file("dup.ini", "[slot1]\nprofile = auto\n\n[slot1]\nprofile = auto\n");
    EXPECT(path != NULL);
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    EXPECT(config_load_file(&cfg, path, false, NULL) < 0);
    return 0;
}

static int test_unknown_key_warns_not_fails(void)
{
    if (ensure_base() != 0) {
        SKIP("cannot create temp dir");
    }
    const char *path = write_file("unknown.ini",
        "[general]\nslots = 1\nquantum_flux = 42\n[bogussection]\nfoo = bar\n");
    EXPECT(path != NULL);
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    struct vpad_config_error err;
    int rc = config_load_file(&cfg, path, false, &err);
    EXPECT_EQ_INT(rc, 0);
    EXPECT(cfg.warnings >= 2u);
    EXPECT_EQ_INT(cfg.slots, 1u);
    return 0;
}

static int test_explicit_missing_file(void)
{
    if (ensure_base() != 0) {
        SKIP("cannot create temp dir");
    }
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    struct vpad_config_error err;
    int rc = config_load_file(&cfg, "/nonexistent-dir-vpad/vpad.ini", true, &err);
    EXPECT_EQ_INT(rc, -ENOENT);
    EXPECT(strstr(err.message, "nonexistent-dir-vpad") != NULL);
    EXPECT_EQ_INT(err.line, 0u);
    return 0;
}

/* --- profile body validation (docs/ARCHITECTURE.md §4.5) -------------------- */

static int test_profile_body_valid(void)
{
    if (ensure_base() != 0) {
        SKIP("cannot create temp dir");
    }
    const char *path = write_file("prof.ini",
        "[profile:pad]\n"
        "match = vidpid:045e:028e, name:Xbox *\n"
        "match = uniq:aa:bb:cc\n"
        "a = BTN_A\n"
        "b = BTN_EAST, BTN_C\n"
        "dpad_up = BTN_DPAD_UP\n"
        "dpad_down = ABS_HAT0Y:1\n"
        "left_x = ABS_X\n"
        "left_x_min = -4096\n"
        "left_x_max = 4095\n"
        "left_x_deadzone = 1000\n"
        "right_y_invert = yes\n"
        "lt = ABS_Z\n"
        "lt_min = 10\n"
        "lt_max = 200\n"
        "lt_button = BTN_TL2\n"
        "rt = none\n");
    EXPECT(path != NULL);
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    struct vpad_config_error err;
    int rc = config_load_file(&cfg, path, false, &err);
    EXPECT_EQ_INT(rc, 0);
    EXPECT_EQ_INT(cfg.n_profiles, 1u);

    const struct vpad_profile_config *pc = &cfg.profile[0];
    /* repeated match keys and comma lists accumulate (OR semantics). */
    EXPECT_EQ_INT(pc->n_match, 3u);
    EXPECT_EQ_INT(pc->match[0].scheme, VPAD_ID_SCHEME_VIDPID);
    EXPECT_EQ_INT(pc->match[1].scheme, VPAD_ID_SCHEME_NAME);
    EXPECT_EQ_INT(pc->match[2].scheme, VPAD_ID_SCHEME_UNIQ);

    /* BTN_A is an alias of BTN_SOUTH: same resolved code. */
    EXPECT_EQ_INT(pc->n_sources[VCTRL_A], 1u);
    EXPECT_EQ_INT(pc->sources[VCTRL_A][0].ev_type, EV_KEY);
    EXPECT_EQ_INT(pc->sources[VCTRL_A][0].code, BTN_SOUTH);
    EXPECT_EQ_INT(pc->n_sources[VCTRL_B], 2u);
    EXPECT_EQ_INT(pc->sources[VCTRL_B][1].code, BTN_C);

    /* KEY source in dpad_* gets the natural polarity; ABS source keeps it. */
    EXPECT_EQ_INT(pc->sources[VCTRL_DPAD_UP][0].polarity, -1);
    EXPECT_EQ_INT(pc->sources[VCTRL_DPAD_UP][0].code, BTN_DPAD_UP);
    EXPECT_EQ_INT(pc->sources[VCTRL_DPAD_DOWN][0].polarity, 1);
    EXPECT_EQ_INT(pc->sources[VCTRL_DPAD_DOWN][0].code, ABS_HAT0Y);

    /* axis options */
    EXPECT_EQ_INT(pc->axis[0].src_min, -4096);
    EXPECT_EQ_INT(pc->axis[0].src_max, 4095);
    EXPECT_EQ_INT(pc->axis[0].deadzone, 1000);
    EXPECT_EQ_INT(pc->axis[3].invert, true);   /* right_y */

    /* trigger options and digital trigger target */
    EXPECT_EQ_INT(pc->trigger[0].src_min, 10);
    EXPECT_EQ_INT(pc->trigger[0].src_max, 200);
    EXPECT_EQ_INT(pc->n_sources[VCTRL_LT_BUTTON], 1u);
    EXPECT_EQ_INT(pc->sources[VCTRL_LT_BUTTON][0].code, BTN_TL2);

    /* "none" marks the control as explicitly unmapped. */
    EXPECT_EQ_INT(pc->n_sources[VCTRL_RT], 0u);
    EXPECT(pc->ctrl_line[VCTRL_RT] != 0u);
    return 0;
}

static int test_profile_errors(void)
{
    if (ensure_base() != 0) {
        SKIP("cannot create temp dir");
    }
    struct vpad_config cfg;
    struct vpad_config_error err;

    /* unknown control key */
    const char *p1 = write_file("prof_badkey.ini", "[profile:p]\nq = BTN_A\n");
    EXPECT(p1 != NULL);
    config_set_defaults(&cfg);
    EXPECT(config_load_file(&cfg, p1, false, &err) < 0);
    EXPECT_EQ_INT(err.line, 2u);
    EXPECT(strstr(err.message, "q") != NULL);

    /* unknown evdev code name */
    const char *p2 = write_file("prof_badcode.ini", "[profile:p]\na = NOT_A_CODE\n");
    EXPECT(p2 != NULL);
    config_set_defaults(&cfg);
    EXPECT(config_load_file(&cfg, p2, false, &err) < 0);
    EXPECT(strstr(err.message, "NOT_A_CODE") != NULL);

    /* bad match scheme */
    const char *p3 = write_file("prof_badmatch.ini",
                                "[profile:p]\nmatch = magic:foo\n");
    EXPECT(p3 != NULL);
    config_set_defaults(&cfg);
    EXPECT(config_load_file(&cfg, p3, false, &err) < 0);
    EXPECT(strstr(err.message, "magic:foo") != NULL);

    /* ABS source in dpad_* without polarity */
    const char *p4 = write_file("prof_hatnopol.ini",
                                "[profile:p]\ndpad_up = ABS_HAT0Y\n");
    EXPECT(p4 != NULL);
    config_set_defaults(&cfg);
    EXPECT(config_load_file(&cfg, p4, false, &err) < 0);
    EXPECT(strstr(err.message, "polarity") != NULL);

    /* wrong polarity sign for dpad_down */
    const char *p5 = write_file("prof_hatpol.ini",
                                "[profile:p]\ndpad_down = ABS_HAT0Y:-1\n");
    EXPECT(p5 != NULL);
    config_set_defaults(&cfg);
    EXPECT(config_load_file(&cfg, p5, false, &err) < 0);

    /* polarity on a KEY code in dpad_* is rejected */
    const char *p6 = write_file("prof_keypol.ini",
                                "[profile:p]\ndpad_up = BTN_DPAD_UP:1\n");
    EXPECT(p6 != NULL);
    config_set_defaults(&cfg);
    EXPECT(config_load_file(&cfg, p6, false, &err) < 0);

    /* stick control from a button code */
    const char *p7 = write_file("prof_stickbtn.ini", "[profile:p]\nleft_x = BTN_A\n");
    EXPECT(p7 != NULL);
    config_set_defaults(&cfg);
    EXPECT(config_load_file(&cfg, p7, false, &err) < 0);

    /* digital trigger from an axis code */
    const char *p8 = write_file("prof_trigaxis.ini", "[profile:p]\nlt_button = ABS_Z\n");
    EXPECT(p8 != NULL);
    config_set_defaults(&cfg);
    EXPECT(config_load_file(&cfg, p8, false, &err) < 0);

    /* min >= max */
    const char *p9 = write_file("prof_range.ini",
                                "[profile:p]\nleft_x_min = 100\nleft_x_max = 99\n");
    EXPECT(p9 != NULL);
    config_set_defaults(&cfg);
    EXPECT(config_load_file(&cfg, p9, false, &err) < 0);
    EXPECT(strstr(err.message, "min") != NULL);

    /* deadzone out of range */
    const char *p10 = write_file("prof_dz.ini",
                                 "[profile:p]\nleft_x_deadzone = 40000\n");
    EXPECT(p10 != NULL);
    config_set_defaults(&cfg);
    EXPECT(config_load_file(&cfg, p10, false, &err) < 0);

    /* the same physical code mapped by two controls */
    const char *p11 = write_file("prof_dup.ini",
                                 "[profile:p]\na = BTN_A\nb = BTN_SOUTH\n");
    EXPECT(p11 != NULL);
    config_set_defaults(&cfg);
    EXPECT(config_load_file(&cfg, p11, false, &err) < 0);
    EXPECT(strstr(err.message, "twice") != NULL);

    /* 'none' mixed with codes, and trailing comma */
    const char *p12 = write_file("prof_nonelist.ini",
                                 "[profile:p]\na = BTN_A, none\n");
    EXPECT(p12 != NULL);
    config_set_defaults(&cfg);
    EXPECT(config_load_file(&cfg, p12, false, &err) < 0);

    const char *p13 = write_file("prof_trail.ini", "[profile:p]\na = BTN_A,\n");
    EXPECT(p13 != NULL);
    config_set_defaults(&cfg);
    EXPECT(config_load_file(&cfg, p13, false, &err) < 0);

    /* unknown option for a stick */
    const char *p14 = write_file("prof_badopt.ini",
                                 "[profile:p]\nleft_x_squeeze = 3\n");
    EXPECT(p14 != NULL);
    config_set_defaults(&cfg);
    EXPECT(config_load_file(&cfg, p14, false, &err) < 0);
    return 0;
}

static int test_profile_shadow_builtin(void)
{
    if (ensure_base() != 0) {
        SKIP("cannot create temp dir");
    }
    const char *path = write_file("shadow.ini", "[profile:generic]\na = BTN_A\n");
    EXPECT(path != NULL);
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    struct vpad_config_error err;
    EXPECT_EQ_INT(config_load_file(&cfg, path, false, &err), 0);
    EXPECT(cfg.warnings >= 1u);   /* shadowing the built-in warns */
    EXPECT_EQ_INT(config_find_profile(&cfg, "generic"), 0);
    return 0;
}

/* --- device sections and matching --------------------------------------------- */

static int test_device_bad_key(void)
{
    if (ensure_base() != 0) {
        SKIP("cannot create temp dir");
    }
    const char *path = write_file("dev.ini", "[device \"not-a-key\"]\nprofile = auto\n");
    EXPECT(path != NULL);
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    struct vpad_config_error err;
    EXPECT(config_load_file(&cfg, path, false, &err) < 0);
    EXPECT(strstr(err.message, "not-a-key") != NULL);
    return 0;
}

static int test_device_match_precedence(void)
{
    if (ensure_base() != 0) {
        SKIP("cannot create temp dir");
    }
    /* name: declared first, uniq: declared second: the higher-precedence
     * scheme must win regardless of file order. */
    const char *path = write_file("devmatch.ini",
        "[profile:byname]\nmatch = name:Gamepad *\n"
        "a = BTN_A\n\n"
        "[profile:byuniq]\nmatch = uniq:aa:bb:cc:dd:ee:ff\n"
        "a = BTN_B\n\n"
        "[device \"name:Gamepad *\"]\nprofile = byname\n\n"
        "[device \"uniq:aa:bb:cc:dd:ee:ff\"]\nprofile = byuniq\n");
    EXPECT(path != NULL);
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    struct vpad_config_error err;
    EXPECT_EQ_INT(config_load_file(&cfg, path, false, &err), 0);
    EXPECT_EQ_INT(cfg.n_devices, 2u);

    struct vpad_device_info dev = {
        .name = "Gamepad Pro",
        .phys = "",
        .uniq = "aa:bb:cc:dd:ee:ff",
    };
    const struct vpad_device_config *d = config_match_device(&cfg, &dev);
    EXPECT(d != NULL);
    EXPECT(strstr(d->key, "uniq:") != NULL);

    /* without the uniq string the name section matches. */
    dev.uniq = "";
    d = config_match_device(&cfg, &dev);
    EXPECT(d != NULL);
    EXPECT(strstr(d->key, "name:") != NULL);

    /* no section matches an unrelated device. */
    dev.name = "Keyboard";
    dev.phys = "";
    EXPECT(config_match_device(&cfg, &dev) == NULL);
    return 0;
}

static int test_profile_ref_helpers(void)
{
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    EXPECT(config_profile_is_known(&cfg, "auto"));
    EXPECT(config_profile_is_known(&cfg, "default"));
    EXPECT(config_profile_is_known(&cfg, "generic"));
    EXPECT(!config_profile_is_known(&cfg, "nope"));
    EXPECT_EQ_INT(config_find_profile(&cfg, "default"), -1);
    EXPECT(!config_profile_is_known(NULL, "auto"));
    EXPECT(!config_profile_is_known(&cfg, NULL));
    return 0;
}

/* --- path resolution precedence ---------------------------------------------
 * Documented order: --config > VPAD_CONFIG > $XDG_CONFIG_HOME/vpad/vpad.ini
 * > $HOME/.config/vpad/vpad.ini > /etc/vpad/vpad.ini.
 * All filesystem access is inside fresh temp dirs; the final fallback
 * candidate /etc/vpad/vpad.ini is handled by checking host state. */

static int test_precedence_cli_wins(void)
{
    char out[VPAD_CONFIG_PATH_MAX];
    bool expl = false;
    EXPECT_EQ_INT(config_resolve_path("/tmp/explicit-vpad.ini", out, &expl), 0);
    EXPECT(strcmp(out, "/tmp/explicit-vpad.ini") == 0);
    EXPECT_EQ_INT(expl, true);
    return 0;
}

static int test_precedence_env_over_xdg(void)
{
    if (ensure_base() != 0) {
        SKIP("cannot create temp dir");
    }
    struct saved_env saved;
    env_snapshot(&saved);
    if (env_sandbox("h_env", "x_env") != 0) {
        env_restore(&saved);
        SKIP("cannot sandbox env");
    }
    if (make_dir("x_env/vpad") != 0) {
        env_restore(&saved);
        SKIP("mkdir");
    }
    const char *xdg_file = write_file("x_env/vpad/vpad.ini", "[general]\nslots = 3\n");
    const char *env_file = write_file("env.ini", "[general]\nslots = 4\n");
    EXPECT(xdg_file != NULL && env_file != NULL);
    EXPECT_EQ_INT(setenv("VPAD_CONFIG", env_file, 1), 0);

    char out[VPAD_CONFIG_PATH_MAX];
    bool expl = false;
    int rc = config_resolve_path(NULL, out, &expl);
    env_restore(&saved);
    EXPECT_EQ_INT(rc, 0);
    EXPECT(strcmp(out, env_file) == 0);
    EXPECT_EQ_INT(expl, true);
    return 0;
}

static int test_precedence_xdg_over_home(void)
{
    if (ensure_base() != 0) {
        SKIP("cannot create temp dir");
    }
    struct saved_env saved;
    env_snapshot(&saved);
    if (env_sandbox("h_xdg", "x_xdg") != 0) {
        env_restore(&saved);
        SKIP("cannot sandbox env");
    }
    if (make_dir("x_xdg/vpad") != 0 || make_dir("h_xdg/.config") != 0 ||
        make_dir("h_xdg/.config/vpad") != 0) {
        env_restore(&saved);
        SKIP("mkdir");
    }
    const char *xdg_file = write_file("x_xdg/vpad/vpad.ini", "[general]\nslots = 3\n");
    const char *home_file = write_file("h_xdg/.config/vpad/vpad.ini", "[general]\nslots = 5\n");
    EXPECT(xdg_file != NULL && home_file != NULL);

    char out[VPAD_CONFIG_PATH_MAX];
    bool expl = false;
    int rc = config_resolve_path(NULL, out, &expl);
    env_restore(&saved);
    EXPECT_EQ_INT(rc, 0);
    EXPECT(strcmp(out, xdg_file) == 0);
    EXPECT_EQ_INT(expl, false);
    return 0;
}

static int test_precedence_home_fallback(void)
{
    if (ensure_base() != 0) {
        SKIP("cannot create temp dir");
    }
    struct saved_env saved;
    env_snapshot(&saved);
    if (env_sandbox("h_home", "x_home") != 0) {
        env_restore(&saved);
        SKIP("cannot sandbox env");
    }
    if (make_dir("h_home/.config") != 0 || make_dir("h_home/.config/vpad") != 0) {
        env_restore(&saved);
        SKIP("mkdir");
    }
    const char *home_file = write_file("h_home/.config/vpad/vpad.ini", "[general]\nslots = 5\n");
    EXPECT(home_file != NULL);

    char out[VPAD_CONFIG_PATH_MAX];
    bool expl = false;
    int rc = config_resolve_path(NULL, out, &expl);
    env_restore(&saved);
    EXPECT_EQ_INT(rc, 0);
    EXPECT(strcmp(out, home_file) == 0);
    return 0;
}

static int test_precedence_none_found(void)
{
    if (ensure_base() != 0) {
        SKIP("cannot create temp dir");
    }
    struct saved_env saved;
    env_snapshot(&saved);
    if (env_sandbox("h_none", "x_none") != 0) {
        env_restore(&saved);
        SKIP("cannot sandbox env");
    }
    char out[VPAD_CONFIG_PATH_MAX];
    bool expl = false;
    int rc = config_resolve_path(NULL, out, &expl);
    env_restore(&saved);
    if (access("/etc/vpad/vpad.ini", R_OK) == 0) {
        /* Host has a system config: the documented last candidate wins. */
        EXPECT_EQ_INT(rc, 0);
        EXPECT(strcmp(out, "/etc/vpad/vpad.ini") == 0);
    } else {
        EXPECT_EQ_INT(rc, -ENOENT);
        EXPECT_EQ_INT(out[0], '\0');
        EXPECT_EQ_INT(expl, false);
    }
    return 0;
}

void suite_config(void)
{
    RUN(test_defaults);
    RUN(test_parse_valid);
    RUN(test_case_insensitive_keys);
    RUN(test_malformed_reports_file_and_line);
    RUN(test_invalid_values);
    RUN(test_grab_failed);
    RUN(test_sink_key);
    RUN(test_socket_key);
    RUN(test_undefined_profile_reference);
    RUN(test_slot_section_exceeds_slots);
    RUN(test_duplicate_slot_section);
    RUN(test_unknown_key_warns_not_fails);
    RUN(test_explicit_missing_file);
    RUN(test_profile_body_valid);
    RUN(test_profile_errors);
    RUN(test_profile_shadow_builtin);
    RUN(test_device_bad_key);
    RUN(test_device_match_precedence);
    RUN(test_profile_ref_helpers);
    RUN(test_precedence_cli_wins);
    RUN(test_precedence_env_over_xdg);
    RUN(test_precedence_xdg_over_home);
    RUN(test_precedence_home_fallback);
    RUN(test_precedence_none_found);
}
