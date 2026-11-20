/* main.c - v-pad command line entry point.
 *
 * Milestone M0 delivers configuration validation only. The daemon runtime
 * (virtual pads, event loop) arrives with M1+.
 *
 * Exit codes:
 *   0  success
 *   1  runtime or configuration failure
 *   2  usage error
 */
#include "config.h"
#include "log.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VPAD_VERSION "0.0.0 (milestone M0)"

static void usage(FILE *out, const char *prog)
{
    fprintf(out,
            "usage: %s [options]\n"
            "\n"
            "options:\n"
            "  -c, --config <path>  use this config file (must exist)\n"
            "  -C, --check-config   validate and print the effective config\n"
            "  -h, --help           show this help\n"
            "  -V, --version        print version\n"
            "\n"
            "Config precedence: --config > $VPAD_CONFIG >\n"
            "$XDG_CONFIG_HOME/vpad/vpad.ini > ~/.config/vpad/vpad.ini >\n"
            "/etc/vpad/vpad.ini\n",
            prog);
}

int main(int argc, char **argv)
{
    const char *prog = (argc > 0 && argv[0] != NULL) ? argv[0] : "vpad";
    const char *cli_config = NULL;
    bool check_config = false;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "--config") == 0 || strcmp(arg, "-c") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "vpad: %s requires an argument\n", arg);
                usage(stderr, prog);
                return 2;
            }
            cli_config = argv[++i];
        } else if (strcmp(arg, "--check-config") == 0 ||
                   strcmp(arg, "-C") == 0) {
            check_config = true;
        } else if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            usage(stdout, prog);
            return 0;
        } else if (strcmp(arg, "--version") == 0 || strcmp(arg, "-V") == 0) {
            printf("v-pad %s\n", VPAD_VERSION);
            return 0;
        } else {
            fprintf(stderr, "vpad: unknown option '%s'\n", arg);
            usage(stderr, prog);
            return 2;
        }
    }

    struct vpad_config cfg;
    config_set_defaults(&cfg);

    char path[VPAD_CONFIG_PATH_MAX];
    bool explicit_source = false;
    int rc = config_resolve_path(cli_config, path, &explicit_source);
    if (rc == -ENOENT) {
        log_info("no configuration file found; using built-in defaults "
                 "(slots = %u)", cfg.slots);
    } else if (rc != 0) {
        fprintf(stderr, "vpad: cannot resolve config path: %s\n",
                strerror(-rc));
        return 1;
    } else {
        struct vpad_config_error err;
        rc = config_load_file(&cfg, path, explicit_source, &err);
        if (rc != 0) {
            if (err.message[0] != '\0') {
                fprintf(stderr, "vpad: config error: %s", err.message);
                if (err.line != 0u) {
                    fprintf(stderr, " (at line %u)", err.line);
                }
                fputc('\n', stderr);
            } else {
                fprintf(stderr, "vpad: failed to load config '%s': %s\n", path,
                        strerror(-rc));
            }
            return 1;
        }
    }

    log_set_level(cfg.log_level);

    if (check_config) {
        config_print(&cfg, stdout);
        return 0;
    }

    fprintf(stderr,
            "vpad: the daemon runtime is not implemented in this build "
            "(milestone M0); configuration is valid. "
            "Use --check-config to print it.\n");
    return 1;
}
