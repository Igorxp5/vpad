/* ipc.h - daemon query socket and the live-status protocol.
 * Line-oriented text protocol over an AF_UNIX SOCK_STREAM listener; the
 * versioned specification is pinned in docs/ARCHITECTURE.md §4.6.
 * Public interface only. */
#ifndef VPAD_IPC_H
#define VPAD_IPC_H

#include "config/config.h"
#include "virtual/identity.h"

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Protocol version carried in the status reply header. Bump on any
 * incompatible framing or field change (§4.6). */
#define VPAD_IPC_PROTO_VERSION 1u

/* Request line cap, including the terminating newline. Longer requests
 * are rejected with an error line (the connection is then closed). It
 * must fit the longest `map <absolute-device-node>` request. */
#define VPAD_IPC_REQ_MAX 256u

/* Parsed request argument cap (device node for `map`), NUL-terminated. */
#define VPAD_IPC_ARG_MAX 200u

/* Fixed response buffer size. ipc_format_status() fails with -ENOSPC
 * when a snapshot would not fit; the daemon never allocates here. */
#define VPAD_IPC_RESP_MAX 32768u

/* Verbs accepted in a request line (lowercase, verbatim). */
enum vpad_ipc_cmd {
    VPAD_IPC_CMD_STATUS = 0,
    VPAD_IPC_CMD_MAP,                  /* "map <absolute-device-node>" */
};

/* One parsed request line (§4.6). `arg` is empty for verbs without an
 * argument. */
struct ipc_request {
    int cmd;                           /* enum vpad_ipc_cmd */
    char arg[VPAD_IPC_ARG_MAX];
};

/* One slot row of the daemon status snapshot (§4.6). */
struct vpad_status_slot {
    uint32_t index;                    /* 1-based slot number */
    char pad_name[64];                 /* "vpad Slot N" (§5.1) */
    uint16_t vendor;                   /* 0x045e */
    uint16_t product;                  /* 0x028e */
    uint16_t version;                  /* 0x0114 + (index - 1) */
    char pad_phys[64];                 /* "vpad/slotN" */
    bool bound;                        /* a physical source is attached */
    char source_name[64];              /* EVIOCGNAME of the bound unit */
    char identity_key[VPAD_IDENTITY_KEY_MAX]; /* canonical key (§4.4),
                                               * empty when none exists */
    char profile[VPAD_NAME_MAX];       /* active mapping profile name */
};

/* Full status table served by the daemon: one row per configured slot. */
struct vpad_status_snapshot {
    uint32_t n_slots;
    struct vpad_status_slot slots[VPAD_MAX_SLOTS];
};

/* Map-lease callbacks (docs/ARCHITECTURE.md §4.6). The daemon supplies
 * these so a `map <device-node>` request releases the exclusive grab on
 * the named source and re-acquires it when the lease ends (the client
 * closes the connection, normally after the wizard). */
struct ipc_map_ops {
    /* Release the source at `path` (EVIOCGRAB 0). Return 0 when released
     * or nothing was bound at that path, else negative errno. */
    int (*release)(void *ctx, const char *path);
    /* Re-acquire the source at `path` after the lease ended. */
    void (*resume)(void *ctx, const char *path);
    void *ctx;
};

/* Daemon-side query socket. Fixed-size context, no heap. */
struct ipc_server {
    int fd;                            /* listener fd, -1 when closed */
    char path[VPAD_SOCKET_PATH_MAX + 1];
    int lease_fd;                      /* active map-lease conn, -1 = none */
    char lease_path[PATH_MAX];         /* device node the lease released */
    const struct ipc_map_ops *map_ops; /* callbacks for the active lease */
};

/* Opens the listener: creates missing parent directories (mode 0700),
 * binds, chmods the socket 0600 and listens (backlog 4, nonblocking).
 * Stale socket handling: when bind fails with EADDRINUSE, a probe
 * connect tells whether the endpoint is alive - a live listener yields
 * -EADDRINUSE (another daemon is running), a dead one (refused or not a
 * socket) is unlinked and the bind is retried once. Returns 0 or
 * negative errno (-EINVAL, -ENAMETOOLONG, -EADDRINUSE, ...). */
int ipc_server_open(struct ipc_server *srv, const char *path);

/* Handles at most one client connection: accept, read one request line
 * (bounded by VPAD_IPC_REQ_MAX with SO_RCVTIMEO), answer, then close
 * (status and errors) or keep the connection as a map lease. Concurrent
 * clients are serialized by the caller (one serve per epoll wakeup).
 * Mid-request disconnects close quietly and return 0. `map` may be NULL
 * when the caller does not support map leases. Returns 0 (nothing to do
 * or handled), 1 (a map lease started: service the fd from
 * ipc_server_lease_fd() with ipc_server_lease_event()), or a negative
 * errno worth logging. */
int ipc_server_serve(struct ipc_server *srv,
                     const struct vpad_status_snapshot *snap,
                     const struct ipc_map_ops *map);

/* fd of the active map lease, or -1 when none. */
int ipc_server_lease_fd(const struct ipc_server *srv);

/* Services an active lease connection: ends the lease, closes the
 * connection and calls map->resume (falling back to the ops captured by
 * ipc_server_serve). Returns 0 or -EINVAL. */
int ipc_server_lease_event(struct ipc_server *srv,
                           const struct ipc_map_ops *map);

/* Closes the listener and unlinks the socket path. Any active lease
 * connection is closed too (without resuming: the caller is shutting
 * down). Safe when closed. */
void ipc_server_close(struct ipc_server *srv);

/* Client side used by `vpad list`: connect, send one request line, read
 * the whole response into out (NUL-terminated, bounded). connect()
 * errors map through (-ENOENT: no socket file; -ECONNREFUSED: stale
 * socket file or dead daemon; -ENAMETOOLONG: overlong path). Read
 * timeouts yield -ETIMEDOUT, oversized responses -EMSGSIZE. */
int ipc_client_query(const char *path, const char *request,
                     char *out, size_t out_size, size_t *out_len);

/* Client side of the map lease (`vpad map`): connect, send
 * "map <device_node>\n", read the one-line reply and - on an `ok` -
 * return the still-open connection fd through *out_fd (the daemon holds
 * the grab released until that fd is closed with ipc_client_map_end()).
 * Any other reply or a connection error returns a negative errno and
 * nothing is left open. */
int ipc_client_map_begin(const char *path, const char *device_node,
                         int *out_fd);
void ipc_client_map_end(int fd);

/* --- pure protocol helpers (unit-testable without sockets) ----------- */

/* Parses one request line (NUL-terminated, newline stripped) into out.
 * Returns 0 or -EINVAL (unknown verb, missing/invalid argument). */
int ipc_parse_request(const char *line, struct ipc_request *out);

/* Serializes a snapshot into out (§4.6 framing). *out_len receives the
 * length on success. Returns 0, -EINVAL or -ENOSPC. */
int ipc_format_status(const struct vpad_status_snapshot *snap,
                      char *out, size_t out_size, size_t *out_len);

/* Strict parser for a formatted status reply. Validates the version
 * header, field order, quoting and escapes. Returns 0, -EINVAL or
 * -EBADMSG (malformed/oversized reply). */
int ipc_parse_status(const char *text, struct vpad_status_snapshot *out);

#endif /* VPAD_IPC_H */
