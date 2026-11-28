/* ipc.c - daemon query socket and the live-status protocol.
 * The wire format is pinned in docs/ARCHITECTURE.md §4.6. Fixed buffers
 * only: the daemon event loop performs no heap allocation here. */
#include "control/ipc.h"
#include "core/log.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

/* Client I/O guard: a stalled client can never block the daemon or
 * `vpad list` longer than this. */
#define IPC_IO_TIMEOUT_SEC 2

/* --- request parsing ------------------------------------------------------ */

int ipc_parse_request(const char *line, struct ipc_request *out)
{
    if (line == NULL || out == NULL) {
        return -EINVAL;
    }
    memset(out, 0, sizeof(*out));
    if (strcmp(line, "status") == 0) {
        out->cmd = VPAD_IPC_CMD_STATUS;
        return 0;
    }
    static const char map_prefix[] = "map ";
    if (strncmp(line, map_prefix, sizeof(map_prefix) - 1u) == 0) {
        const char *node = line + (sizeof(map_prefix) - 1u);
        size_t n = strlen(node);
        if (n == 0u || node[0] != '/' || n >= sizeof(out->arg)) {
            return -EINVAL;
        }
        out->cmd = VPAD_IPC_CMD_MAP;
        memcpy(out->arg, node, n + 1u);
        return 0;
    }
    return -EINVAL;
}

/* --- formatting ----------------------------------------------------------- */

struct ipc_fmt {
    char *buf;
    size_t cap;
    size_t len;
};

static int add_bytes(struct ipc_fmt *f, const char *text, size_t n)
{
    if (f->len + n > f->cap) {
        return -ENOSPC;
    }
    memcpy(f->buf + f->len, text, n);
    f->len += n;
    return 0;
}

static int add_lit(struct ipc_fmt *f, const char *text)
{
    return add_bytes(f, text, strlen(text));
}

/* Appends the value as a quoted string: '"' and '\\' are backslash
 * escaped; every other byte < 0x20 or >= 0x7F becomes \xNN (lowercase
 * hex). All other bytes are copied verbatim (§4.6). */
static int add_quoted(struct ipc_fmt *f, const char *in)
{
    if (add_lit(f, "\"") != 0) {
        return -ENOSPC;
    }
    const unsigned char *p = (const unsigned char *)in;
    for (; *p != 0u; p++) {
        unsigned char ch = *p;
        if (ch == '"' || ch == '\\') {
            char esc[2] = { '\\', (char)ch };
            if (add_bytes(f, esc, sizeof(esc)) != 0) {
                return -ENOSPC;
            }
        } else if (ch < 0x20u || ch >= 0x7Fu) {
            char esc[5];
            snprintf(esc, sizeof(esc), "\\x%02x", (unsigned)ch);
            if (add_bytes(f, esc, 4u) != 0) {
                return -ENOSPC;
            }
        } else if (add_bytes(f, (const char *)&ch, 1u) != 0) {
            return -ENOSPC;
        }
    }
    return add_lit(f, "\"");
}

static int add_ushort_hex(struct ipc_fmt *f, uint16_t v)
{
    char tmp[8];
    snprintf(tmp, sizeof(tmp), "%04x", (unsigned)v);
    return add_lit(f, tmp);
}

/* One optional-value field: quoted string when present, the unquoted
 * literal `none` otherwise (§4.6). */
static int add_field_opt(struct ipc_fmt *f, const char *name, bool present,
                         const char *value)
{
    if (add_lit(f, name) != 0) {
        return -ENOSPC;
    }
    if (!present) {
        return add_lit(f, "none");
    }
    return add_quoted(f, value);
}

int ipc_format_status(const struct vpad_status_snapshot *snap,
                      char *out, size_t out_size, size_t *out_len)
{
    if (snap == NULL || out == NULL || out_len == NULL ||
        snap->n_slots > VPAD_MAX_SLOTS) {
        return -EINVAL;
    }
    struct ipc_fmt f = { out, out_size, 0u };

    char head[48];
    snprintf(head, sizeof(head), "vpad-status %u slots=%u\n",
             VPAD_IPC_PROTO_VERSION, snap->n_slots);
    if (add_lit(&f, head) != 0) {
        return -ENOSPC;
    }

    for (uint32_t i = 0; i < snap->n_slots; i++) {
        const struct vpad_status_slot *s = &snap->slots[i];
        char tmp[48];

        snprintf(tmp, sizeof(tmp), "slot=%u pad=", s->index);
        if (add_lit(&f, tmp) != 0 || add_quoted(&f, s->pad_name) != 0 ||
            add_lit(&f, " id=") != 0) {
            return -ENOSPC;
        }
        if (add_ushort_hex(&f, s->vendor) != 0 || add_lit(&f, ":") != 0 ||
            add_ushort_hex(&f, s->product) != 0) {
            return -ENOSPC;
        }
        snprintf(tmp, sizeof(tmp), " version=");
        if (add_lit(&f, tmp) != 0 || add_ushort_hex(&f, s->version) != 0 ||
            add_lit(&f, " phys=") != 0 || add_quoted(&f, s->pad_phys) != 0) {
            return -ENOSPC;
        }
        if (add_field_opt(&f, " bound=", s->bound, s->source_name) != 0 ||
            add_field_opt(&f, " profile=", s->bound, s->profile) != 0 ||
            add_field_opt(&f, " key=",
                          s->bound && s->identity_key[0] != '\0',
                          s->identity_key) != 0 ||
            add_lit(&f, "\n") != 0) {
            return -ENOSPC;
        }
    }

    out[f.len] = '\0';
    *out_len = f.len;
    return 0;
}

/* --- parsing --------------------------------------------------------------- */

static bool eat_lit(const char **c, const char *lit)
{
    size_t n = strlen(lit);
    if (strncmp(*c, lit, n) != 0) {
        return false;
    }
    *c += n;
    return true;
}

static bool eat_dec(const char **c, uint32_t *out)
{
    const char *p = *c;
    if (*p < '0' || *p > '9') {
        return false;
    }
    uint32_t v = 0u;
    while (*p >= '0' && *p <= '9') {
        v = v * 10u + (uint32_t)(*p - '0');
        p++;
    }
    *out = v;
    *c = p;
    return true;
}

static bool eat_hex4(const char **c, uint16_t *out)
{
    const char *p = *c;
    uint16_t v = 0u;
    for (int i = 0; i < 4; i++) {
        char ch = *p;
        unsigned digit;
        if (ch >= '0' && ch <= '9') {
            digit = (unsigned)(ch - '0');
        } else if (ch >= 'a' && ch <= 'f') {
            digit = (unsigned)(ch - 'a') + 10u;
        } else {
            return false;
        }
        v = (uint16_t)((unsigned)v * 16u + digit);
        p++;
    }
    *out = v;
    *c = p;
    return true;
}

/* Reads one quoted value (inverse of add_quoted) into dst. A value that
 * does not fit its field is a malformed reply (-EBADMSG). */
static int eat_quoted(const char **c, char *dst, size_t dst_size)
{
    if (**c != '"') {
        return -EBADMSG;
    }
    (*c)++;
    const char *p = *c;
    size_t n = 0u;
    while (*p != '"') {
        if (*p == '\0' || (unsigned char)*p < 0x20u) {
            return -EBADMSG;                 /* unterminated / raw control */
        }
        char ch = *p;
        if (ch == '\\') {
            p++;
            if (*p == '"' || *p == '\\') {
                ch = *p;
            } else if (*p == 'x') {
                unsigned hi = 0u, lo = 0u;
                const char hx[2] = { p[1], p[2] };
                for (int k = 0; k < 2; k++) {
                    unsigned d;
                    if (hx[k] >= '0' && hx[k] <= '9') {
                        d = (unsigned)(hx[k] - '0');
                    } else if (hx[k] >= 'a' && hx[k] <= 'f') {
                        d = (unsigned)(hx[k] - 'a') + 10u;
                    } else {
                        return -EBADMSG;
                    }
                    if (k == 0) {
                        hi = d;
                    } else {
                        lo = d;
                    }
                }
                ch = (char)(hi * 16u + lo);
                p += 2;
            } else {
                return -EBADMSG;             /* unknown escape */
            }
        }
        if (n + 1u > dst_size) {
            return -EBADMSG;                 /* oversized value */
        }
        dst[n++] = ch;
        p++;
    }
    dst[n] = '\0';
    (*c) = p + 1;                            /* skip closing quote */
    return 0;
}

/* Reads `none` or a quoted value; *present tells which was found. */
static int eat_opt(const char **c, bool *present, char *dst, size_t dst_size)
{
    if (strncmp(*c, "none", 4u) == 0) {
        *c += 4u;
        *present = false;
        return 0;
    }
    *present = true;
    return eat_quoted(c, dst, dst_size);
}

int ipc_parse_status(const char *text, struct vpad_status_snapshot *out)
{
    if (text == NULL || out == NULL) {
        return -EINVAL;
    }

    const char *c = text;
    uint32_t version = 0u;
    uint32_t n_slots = 0u;
    if (!eat_lit(&c, "vpad-status ")) {
        return -EBADMSG;
    }
    if (!eat_dec(&c, &version) || version != VPAD_IPC_PROTO_VERSION ||
        !eat_lit(&c, " slots=") || !eat_dec(&c, &n_slots) ||
        n_slots > VPAD_MAX_SLOTS || *c != '\n') {
        return -EBADMSG;
    }
    c++;

    struct vpad_status_snapshot snap;
    memset(&snap, 0, sizeof(snap));
    snap.n_slots = n_slots;

    for (uint32_t i = 0; i < n_slots; i++) {
        struct vpad_status_slot *s = &snap.slots[i];
        uint32_t index = 0u;
        char sp;
        if (!eat_lit(&c, "slot=") || !eat_dec(&c, &index) ||
            index != i + 1u || !eat_lit(&c, " pad=") ||
            eat_quoted(&c, s->pad_name, sizeof(s->pad_name)) != 0 ||
            !eat_lit(&c, " id=") || !eat_hex4(&c, &s->vendor) ||
            !eat_lit(&c, ":") || !eat_hex4(&c, &s->product)) {
            return -EBADMSG;
        }
        s->index = index;
        s->version = 0u;
        uint16_t v16 = 0u;
        if (!eat_lit(&c, " version=") || !eat_hex4(&c, &v16) ||
            !eat_lit(&c, " phys=") ||
            eat_quoted(&c, s->pad_phys, sizeof(s->pad_phys)) != 0) {
            return -EBADMSG;
        }
        s->version = v16;
        bool present = false;
        if (!eat_lit(&c, " bound=") ||
            eat_opt(&c, &present, s->source_name,
                    sizeof(s->source_name)) != 0) {
            return -EBADMSG;
        }
        s->bound = present;
        if (!eat_lit(&c, " profile=") ||
            eat_opt(&c, &present, s->profile, sizeof(s->profile)) != 0) {
            return -EBADMSG;
        }
        if (!eat_lit(&c, " key=") ||
            eat_opt(&c, &present, s->identity_key,
                    sizeof(s->identity_key)) != 0) {
            return -EBADMSG;
        }
        sp = *c;
        if (sp != '\n') {
            return -EBADMSG;
        }
        c++;
    }

    if (*c != '\0') {
        return -EBADMSG;                     /* trailing garbage */
    }
    *out = snap;
    return 0;
}

/* --- server ----------------------------------------------------------------- */

static int fill_addr(struct sockaddr_un *addr, const char *path)
{
    if (path == NULL || path[0] == '\0' || strlen(path) > VPAD_SOCKET_PATH_MAX) {
        return -ENAMETOOLONG;
    }
    memset(addr, 0, sizeof(*addr));
    addr->sun_family = AF_UNIX;
    snprintf(addr->sun_path, sizeof(addr->sun_path), "%s", path);
    return 0;
}

/* True when a connect() to the existing endpoint succeeds: a live
 * listener owns the path. Refused / missing / not-a-socket means dead. */
static bool endpoint_alive(const char *path)
{
    struct sockaddr_un addr;
    if (fill_addr(&addr, path) != 0) {
        return false;
    }
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return false;
    }
    bool alive = (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    close(fd);
    return alive;
}

/* Creates the parent directory of the socket path (0700). An existing
 * directory or a bare "/name.sock" path is fine. */
static void ensure_parent_dir(const char *path)
{
    const char *slash = strrchr(path, '/');
    if (slash == NULL || slash == path) {
        return;                              /* parent is "/" */
    }
    char dir[VPAD_SOCKET_PATH_MAX + 1];
    size_t n = (size_t)(slash - path);
    if (n > sizeof(dir) - 1u) {
        return;
    }
    memcpy(dir, path, n);
    dir[n] = '\0';
    if (mkdir(dir, 0700) != 0 && errno != EEXIST) {
        log_debug("creating the socket directory '%s' failed: %s", dir,
                  strerror(errno));
    }
}

int ipc_server_open(struct ipc_server *srv, const char *path)
{
    if (srv == NULL) {
        return -EINVAL;
    }
    memset(srv, 0, sizeof(*srv));
    srv->fd = -1;
    srv->lease_fd = -1;

    struct sockaddr_un addr;
    int rc = fill_addr(&addr, path);
    if (rc != 0) {
        return rc;
    }

    ensure_parent_dir(path);

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -errno;
    }

    int bound = bind(fd, (struct sockaddr *)&addr, sizeof(addr));
    if (bound != 0 && errno == EADDRINUSE) {
        if (endpoint_alive(path)) {
            log_warn("another daemon already owns the query socket '%s'",
                     path);
            close(fd);
            return -EADDRINUSE;
        }
        /* Stale endpoint (dead listener or non-socket file): unlink and
         * retry once. */
        if (unlink(path) != 0 && errno != ENOENT) {
            int err = errno;
            close(fd);
            return -err;
        }
        bound = bind(fd, (struct sockaddr *)&addr, sizeof(addr));
    }
    if (bound != 0) {
        int err = errno;
        close(fd);
        return -err;
    }

    /* Owner-only access. chmod targets the directory entry (connect()
     * permission checks go through the path), avoiding any bind/fd
     * inode aliasing differences. */
    if (chmod(path, 0600) != 0) {
        int err = errno;
        close(fd);
        unlink(path);
        return -err;
    }
    if (listen(fd, 4) != 0) {
        int err = errno;
        close(fd);
        unlink(path);
        return -err;
    }
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {
        int err = errno;
        close(fd);
        unlink(path);
        return -err;
    }

    srv->fd = fd;
    snprintf(srv->path, sizeof(srv->path), "%s", path);
    return 0;
}

/* Writes the whole buffer, honoring SO_SNDTIMEO. Returns 0 or -errno. */
static int write_all(int fd, const char *buf, size_t len)
{
    size_t done = 0u;
    while (done < len) {
        ssize_t w = send(fd, buf + done, len - done, MSG_NOSIGNAL);
        if (w < 0) {
            return -errno;
        }
        done += (size_t)w;
    }
    return 0;
}

static int serve_error(int conn, const char *reason)
{
    char line[64];
    snprintf(line, sizeof(line), "error %s\n", reason);
    int rc = write_all(conn, line, strlen(line));
    close(conn);
    return rc;
}

int ipc_server_serve(struct ipc_server *srv,
                     const struct vpad_status_snapshot *snap,
                     const struct ipc_map_ops *map)
{
    if (srv == NULL || srv->fd < 0 || snap == NULL) {
        return -EINVAL;
    }

    int conn = accept4(srv->fd, NULL, NULL, SOCK_CLOEXEC);
    if (conn < 0) {
        /* Level-triggered spurious wakeups and client aborts before the
         * handshake are normal. */
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == ECONNABORTED) {
            return 0;
        }
        return -errno;
    }

    struct timeval tv = { IPC_IO_TIMEOUT_SEC, 0 };
    (void)setsockopt(conn, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(conn, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    char req[VPAD_IPC_REQ_MAX];
    size_t n = 0u;
    size_t nl = 0u;
    bool have_nl = false;
    while (!have_nl) {
        ssize_t r = read(conn, req + n, sizeof(req) - n - 1u);
        if (r < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                break;                       /* timeout: treat as abort */
            }
            int err = errno;
            close(conn);
            return -err;
        }
        if (r == 0) {
            break;                           /* EOF, possibly mid-request */
        }
        n += (size_t)r;
        req[n] = '\0';
        char *pos = memchr(req, '\n', n);
        if (pos != NULL) {
            nl = (size_t)(pos - req);
            have_nl = true;
        } else if (n + 1u >= sizeof(req)) {
            return serve_error(conn, "request-too-long");
        }
    }

    if (n == 0u) {
        close(conn);                         /* connected and said nothing */
        return 0;
    }
    if (!have_nl) {
        close(conn);                         /* truncated request: no reply */
        return 0;
    }

    if (nl > 0u && req[nl - 1u] == '\r') {
        nl--;                                /* tolerate CRLF clients */
    }
    req[nl] = '\0';

    struct ipc_request parsed;
    if (ipc_parse_request(req, &parsed) != 0) {
        return serve_error(conn, "bad-request");
    }

    if (parsed.cmd == VPAD_IPC_CMD_MAP) {
        if (map == NULL || map->release == NULL) {
            return serve_error(conn, "bad-request");
        }
        if (srv->lease_fd >= 0) {
            return serve_error(conn, "busy");
        }
        int rrc = map->release(map->ctx, parsed.arg);
        if (rrc != 0) {
            return serve_error(conn, "cannot-release");
        }
        int wrc = write_all(conn, "ok\n", 3u);
        if (wrc != 0) {
            /* The client vanished before reading the reply: undo the
             * release so the daemon keeps owning the source. */
            if (map->resume != NULL) {
                map->resume(map->ctx, parsed.arg);
            }
            close(conn);
            return wrc;
        }
        srv->lease_fd = conn;
        srv->map_ops = map;
        snprintf(srv->lease_path, sizeof(srv->lease_path), "%s", parsed.arg);
        return 1;
    }

    if (parsed.cmd != VPAD_IPC_CMD_STATUS) {
        return serve_error(conn, "bad-request");
    }

    /* Fixed stack buffer: the event loop performs no heap allocation
     * (AGENTS.md); no static state outside the daemon context. */
    char resp[VPAD_IPC_RESP_MAX];
    size_t rlen = 0u;
    int rc = ipc_format_status(snap, resp, sizeof(resp), &rlen);
    if (rc == -ENOSPC) {
        return serve_error(conn, "status-too-large");
    }
    if (rc != 0) {
        return serve_error(conn, "internal-error");
    }
    rc = write_all(conn, resp, rlen);
    close(conn);
    return rc;
}

int ipc_server_lease_fd(const struct ipc_server *srv)
{
    return (srv != NULL) ? srv->lease_fd : -1;
}

int ipc_server_lease_event(struct ipc_server *srv,
                           const struct ipc_map_ops *map)
{
    if (srv == NULL || srv->lease_fd < 0) {
        return -EINVAL;
    }
    int conn = srv->lease_fd;
    /* Drain whatever the client sent before closing (an explicit
     * "end-map" or just EOF); the content is irrelevant. */
    char drain[64];
    while (recv(conn, drain, sizeof(drain), MSG_DONTWAIT) > 0) {
        /* keep draining */
    }
    close(conn);
    srv->lease_fd = -1;

    const struct ipc_map_ops *ops = (map != NULL) ? map : srv->map_ops;
    if (ops != NULL && ops->resume != NULL && srv->lease_path[0] != '\0') {
        ops->resume(ops->ctx, srv->lease_path);
    }
    srv->lease_path[0] = '\0';
    srv->map_ops = NULL;
    return 0;
}

void ipc_server_close(struct ipc_server *srv)
{
    if (srv == NULL) {
        return;
    }
    if (srv->lease_fd >= 0) {
        close(srv->lease_fd);
        srv->lease_fd = -1;
    }
    srv->lease_path[0] = '\0';
    srv->map_ops = NULL;
    if (srv->fd >= 0) {
        close(srv->fd);
        srv->fd = -1;
    }
    if (srv->path[0] != '\0') {
        if (unlink(srv->path) != 0 && errno != ENOENT) {
            log_warn("removing the query socket '%s' failed: %s", srv->path,
                     strerror(errno));
        }
        srv->path[0] = '\0';
    }
}

/* --- client ------------------------------------------------------------------- */

int ipc_client_query(const char *path, const char *request,
                     char *out, size_t out_size, size_t *out_len)
{
    if (request == NULL || out == NULL || out_len == NULL || out_size < 1u) {
        return -EINVAL;
    }
    struct sockaddr_un addr;
    int rc = fill_addr(&addr, path);
    if (rc != 0) {
        return rc;
    }

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -errno;
    }
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        int err = errno;
        close(fd);
        return -err;
    }
    struct timeval tv = { IPC_IO_TIMEOUT_SEC, 0 };
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    size_t rlen = strlen(request);
    rc = write_all(fd, request, rlen);
    if (rc != 0) {
        close(fd);
        return rc;
    }

    size_t n = 0u;
    for (;;) {
        ssize_t r = read(fd, out + n, out_size - n - 1u);
        if (r < 0) {
            int err = errno;
            close(fd);
            return (err == EAGAIN || err == EWOULDBLOCK) ? -ETIMEDOUT : -err;
        }
        if (r == 0) {
            break;                           /* server closed: full reply */
        }
        n += (size_t)r;
        if (n + 1u >= out_size) {
            close(fd);
            return -EMSGSIZE;                /* oversized reply */
        }
    }
    close(fd);
    out[n] = '\0';
    *out_len = n;
    return 0;
}

/* --- map-lease client (docs/ARCHITECTURE.md §4.6) ---------------------------- */

/* Reads one '\n'-terminated reply line into out (bounded). Returns 0, or
 * negative errno (-ETIMEDOUT on timeout, -EMSGSIZE when oversized). */
static int read_line(int fd, char *out, size_t out_size)
{
    size_t n = 0u;
    while (n + 1u < out_size) {
        char c;
        ssize_t r = recv(fd, &c, 1u, 0);
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            return (errno == EAGAIN || errno == EWOULDBLOCK) ? -ETIMEDOUT
                                                             : -errno;
        }
        if (r == 0) {
            break;                           /* server closed */
        }
        if (c == '\n') {
            out[n] = '\0';
            return 0;
        }
        out[n++] = c;
    }
    out[n] = '\0';
    return (n + 1u < out_size) ? 0 : -EMSGSIZE;
}

int ipc_client_map_begin(const char *path, const char *device_node,
                         int *out_fd)
{
    if (path == NULL || device_node == NULL || out_fd == NULL ||
        device_node[0] != '/') {
        return -EINVAL;
    }
    struct sockaddr_un addr;
    int rc = fill_addr(&addr, path);
    if (rc != 0) {
        return rc;
    }

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -errno;
    }
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        int err = errno;
        close(fd);
        return -err;
    }
    struct timeval tv = { IPC_IO_TIMEOUT_SEC, 0 };
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    char req[VPAD_IPC_REQ_MAX];
    int len = snprintf(req, sizeof(req), "map %s\n", device_node);
    if (len < 0 || (size_t)len >= sizeof(req)) {
        close(fd);
        return -ENAMETOOLONG;
    }
    rc = write_all(fd, req, (size_t)len);
    if (rc != 0) {
        close(fd);
        return rc;
    }

    char line[64];
    rc = read_line(fd, line, sizeof(line));
    if (rc != 0) {
        close(fd);
        return rc;
    }
    if (strcmp(line, "ok") == 0) {
        *out_fd = fd;
        return 0;
    }
    close(fd);
    if (strcmp(line, "error busy") == 0) {
        return -EBUSY;
    }
    if (strcmp(line, "error cannot-release") == 0) {
        return -EPERM;
    }
    return -EPROTO;
}

void ipc_client_map_end(int fd)
{
    if (fd >= 0) {
        /* Closing the connection is the lease release signal. */
        (void)close(fd);
    }
}
