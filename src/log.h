/* log.h - leveled logger for v-pad. Public interface only. */
#ifndef VPAD_LOG_H
#define VPAD_LOG_H

enum vpad_log_level {
    VPAD_LOG_ERROR = 0,
    VPAD_LOG_WARN  = 1,
    VPAD_LOG_INFO  = 2,
    VPAD_LOG_DEBUG = 3,
    VPAD_LOG_TRACE = 4,
};

/* Maps a level name ("error", "warn", ...) to the enum. Returns 0 on
 * success, -1 when the name is unknown. */
int log_level_from_string(const char *name, enum vpad_log_level *out);

/* Level name for printing; never NULL. */
const char *log_level_name(enum vpad_log_level level);

/* Threshold state. This single instance is owned by the daemon context;
 * it is the only process-wide mutable state in v-pad. */
void log_set_level(enum vpad_log_level level);
enum vpad_log_level log_get_level(void);

/* Formats and writes one leveled record to stderr with source context.
 * Records above the current threshold are dropped. */
void log_msg(enum vpad_log_level level, const char *file, unsigned int line,
             const char *fmt, ...)
    __attribute__((format(printf, 4, 5)));

#define log_error(...) \
    log_msg(VPAD_LOG_ERROR, __FILE__, __LINE__, __VA_ARGS__)
#define log_warn(...) \
    log_msg(VPAD_LOG_WARN, __FILE__, __LINE__, __VA_ARGS__)
#define log_info(...) \
    log_msg(VPAD_LOG_INFO, __FILE__, __LINE__, __VA_ARGS__)
#define log_debug(...) \
    log_msg(VPAD_LOG_DEBUG, __FILE__, __LINE__, __VA_ARGS__)
#define log_trace(...) \
    log_msg(VPAD_LOG_TRACE, __FILE__, __LINE__, __VA_ARGS__)

#endif /* VPAD_LOG_H */
