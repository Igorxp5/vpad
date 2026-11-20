/* log.c - leveled logger implementation. */
#include "core/log.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static enum vpad_log_level g_threshold = VPAD_LOG_INFO;

static const char *const level_names[] = {
    "error", "warn", "info", "debug", "trace",
};

#define LEVEL_COUNT (sizeof(level_names) / sizeof(level_names[0]))

int log_level_from_string(const char *name, enum vpad_log_level *out)
{
    if (name == NULL || out == NULL) {
        return -1;
    }
    for (size_t i = 0; i < LEVEL_COUNT; i++) {
        if (strcmp(name, level_names[i]) == 0) {
            *out = (enum vpad_log_level)i;
            return 0;
        }
    }
    return -1;
}

const char *log_level_name(enum vpad_log_level level)
{
    if ((unsigned int)level >= LEVEL_COUNT) {
        return "unknown";
    }
    return level_names[(size_t)level];
}

void log_set_level(enum vpad_log_level level)
{
    g_threshold = level;
}

enum vpad_log_level log_get_level(void)
{
    return g_threshold;
}

void log_msg(enum vpad_log_level level, const char *file, unsigned int line,
             const char *fmt, ...)
{
    if ((unsigned int)level > (unsigned int)g_threshold) {
        return;
    }

    va_list args;
    va_start(args, fmt);
    fprintf(stderr, "vpad %s: %s:%u: ", log_level_name(level), file, line);
    vfprintf(stderr, fmt, args);
    fputc('\n', stderr);
    va_end(args);
}
