/* test_config.c - config module: defaults, INI parsing, error reporting,
 * path precedence. Deterministic: uses fresh temp dirs and explicit env. */
#include "config.h"
#include "log.h"
#include "test.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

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
    EXPECT(strcmp(cfg.profiles[0], "xbox360") == 0);
    EXPECT_EQ_INT(cfg.n_devices, 1u);
    EXPECT_EQ_INT(cfg.warnings, 0u);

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

/* --- grab_failed policy key (M2) --------------------------------------------- */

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
    RUN(test_undefined_profile_reference);
    RUN(test_slot_section_exceeds_slots);
    RUN(test_duplicate_slot_section);
    RUN(test_unknown_key_warns_not_fails);
    RUN(test_explicit_missing_file);
    RUN(test_precedence_cli_wins);
    RUN(test_precedence_env_over_xdg);
    RUN(test_precedence_xdg_over_home);
    RUN(test_precedence_home_fallback);
    RUN(test_precedence_none_found);
}
