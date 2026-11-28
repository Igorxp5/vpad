/* test_ipc.c - unit tests for the query-socket protocol and server/client
 * (docs/ARCHITECTURE.md §4.6). Deterministic: AF_UNIX sockets in a temp
 * directory, status snapshots built in memory. No uinput, no daemon. */
#include "control/ipc.h"
#include "test.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

/* --- helpers --------------------------------------------------------------- */

static int make_tmpdir(char *tmpl, size_t size)
{
    snprintf(tmpl, size, "/tmp/opencode/vpad-ipc-XXXXXX");
    if (mkdtemp(tmpl) == NULL) {
        snprintf(tmpl, size, "/tmp/vpad-ipc-XXXXXX");
        if (mkdtemp(tmpl) == NULL) {
            return -1;
        }
    }
    return 0;
}

static void sock_path(char *out, size_t size, const char *dir, const char *name)
{
    snprintf(out, size, "%s/%s", dir, name);
}

/* A representative two-slot snapshot: slot 1 bound with awkward bytes in
 * the names, slot 2 free. */
static void make_snapshot(struct vpad_status_snapshot *snap)
{
    memset(snap, 0, sizeof(*snap));
    snap->n_slots = 2u;

    snap->slots[0].index = 1u;
    snprintf(snap->slots[0].pad_name, sizeof(snap->slots[0].pad_name),
             "vpad Slot 1");
    snprintf(snap->slots[0].pad_phys, sizeof(snap->slots[0].pad_phys),
             "vpad/slot1");
    snap->slots[0].vendor = 0x045eu;
    snap->slots[0].product = 0x028eu;
    snap->slots[0].version = 0x0114u;
    snap->slots[0].bound = true;
    memcpy(snap->slots[0].source_name, "we\"ird\\na\x01m\xc3\xa9", 13u);
    snap->slots[0].source_name[13] = '\0';
    snprintf(snap->slots[0].profile, sizeof(snap->slots[0].profile), "fakes");
    snprintf(snap->slots[0].identity_key, sizeof(snap->slots[0].identity_key),
             "vidpid:1234:5678");

    snap->slots[1].index = 2u;
    snprintf(snap->slots[1].pad_name, sizeof(snap->slots[1].pad_name),
             "vpad Slot 2");
    snprintf(snap->slots[1].pad_phys, sizeof(snap->slots[1].pad_phys),
             "vpad/slot2");
    snap->slots[1].vendor = 0x045eu;
    snap->slots[1].product = 0x028eu;
    snap->slots[1].version = 0x0115u;
    snap->slots[1].bound = false;
}

static int cmp_snapshot(const struct vpad_status_snapshot *a,
                        const struct vpad_status_snapshot *b)
{
    if (a->n_slots != b->n_slots) {
        return 1;
    }
    for (uint32_t i = 0; i < a->n_slots; i++) {
        const struct vpad_status_slot *x = &a->slots[i];
        const struct vpad_status_slot *y = &b->slots[i];
        if (x->index != y->index || x->bound != y->bound ||
            x->vendor != y->vendor || x->product != y->product ||
            x->version != y->version ||
            strcmp(x->pad_name, y->pad_name) != 0 ||
            strcmp(x->pad_phys, y->pad_phys) != 0 ||
            strcmp(x->source_name, y->source_name) != 0 ||
            strcmp(x->profile, y->profile) != 0 ||
            strcmp(x->identity_key, y->identity_key) != 0) {
            return 1;
        }
    }
    return 0;
}

/* --- pure protocol --------------------------------------------------------- */

static int test_parse_request(void)
{
    struct ipc_request r;
    EXPECT_EQ_INT(ipc_parse_request("status", &r), 0);
    EXPECT_EQ_INT(r.cmd, VPAD_IPC_CMD_STATUS);
    EXPECT_EQ_INT(r.arg[0], '\0');

    EXPECT_EQ_INT(ipc_parse_request("map /dev/input/event3", &r), 0);
    EXPECT_EQ_INT(r.cmd, VPAD_IPC_CMD_MAP);
    EXPECT(strcmp(r.arg, "/dev/input/event3") == 0);

    EXPECT_EQ_INT(ipc_parse_request("", &r), -EINVAL);
    EXPECT_EQ_INT(ipc_parse_request("STATUS", &r), -EINVAL);
    EXPECT_EQ_INT(ipc_parse_request("status extra", &r), -EINVAL);
    EXPECT_EQ_INT(ipc_parse_request("bogus", &r), -EINVAL);
    EXPECT_EQ_INT(ipc_parse_request("map", &r), -EINVAL);
    EXPECT_EQ_INT(ipc_parse_request("map ", &r), -EINVAL);
    EXPECT_EQ_INT(ipc_parse_request("map relative", &r), -EINVAL);
    EXPECT_EQ_INT(ipc_parse_request(NULL, &r), -EINVAL);
    EXPECT_EQ_INT(ipc_parse_request("status", NULL), -EINVAL);

    /* An over-long device node is rejected (arg buffer cap). */
    char big[VPAD_IPC_ARG_MAX + 32];
    memcpy(big, "map /", 5u);
    memset(big + 5, 'a', sizeof(big) - 6u);
    big[sizeof(big) - 1u] = '\0';
    EXPECT_EQ_INT(ipc_parse_request(big, &r), -EINVAL);
    return 0;
}

static int test_status_roundtrip(void)
{
    struct vpad_status_snapshot in;
    make_snapshot(&in);

    char text[VPAD_IPC_RESP_MAX];
    size_t len = 0u;
    EXPECT_EQ_INT(ipc_format_status(&in, text, sizeof(text), &len), 0);
    EXPECT(len > 0u && len < sizeof(text));
    EXPECT(strstr(text, "vpad-status 1 slots=2\n") == text);
    EXPECT(strstr(text, " bound=none") != NULL);

    struct vpad_status_snapshot out;
    EXPECT_EQ_INT(ipc_parse_status(text, &out), 0);
    EXPECT_EQ_INT(cmp_snapshot(&in, &out), 0);
    return 0;
}

static int test_status_format_small(void)
{
    struct vpad_status_snapshot in;
    make_snapshot(&in);
    char small[32];
    size_t len = 0u;
    EXPECT_EQ_INT(ipc_format_status(&in, small, sizeof(small), &len), -ENOSPC);

    struct vpad_status_snapshot bad;
    memset(&bad, 0, sizeof(bad));
    bad.n_slots = VPAD_MAX_SLOTS + 1u;
    EXPECT_EQ_INT(ipc_format_status(&bad, small, sizeof(small), &len), -EINVAL);
    return 0;
}

static int test_status_parse_errors(void)
{
    struct vpad_status_snapshot out;
    EXPECT_EQ_INT(ipc_parse_status("", &out), -EBADMSG);
    EXPECT_EQ_INT(ipc_parse_status("hello\n", &out), -EBADMSG);
    /* unsupported protocol version */
    EXPECT_EQ_INT(ipc_parse_status("vpad-status 2 slots=0\n", &out), -EBADMSG);
    /* more slot lines than the header announced */
    EXPECT_EQ_INT(ipc_parse_status(
        "vpad-status 1 slots=1\nslot=1 pad=\"p\" id=045e:028e version=0114 "
        "phys=\"x\" bound=none profile=none key=none\n"
        "slot=2 pad=\"p\" id=045e:028e version=0115 phys=\"x\" bound=none "
        "profile=none key=none\n", &out), -EBADMSG);
    /* missing trailing newline / truncated line */
    EXPECT_EQ_INT(ipc_parse_status("vpad-status 1 slots=0", &out), -EBADMSG);
    /* slot numbering must be sequential from 1 */
    EXPECT_EQ_INT(ipc_parse_status(
        "vpad-status 1 slots=1\nslot=2 pad=\"p\" id=045e:028e version=0114 "
        "phys=\"x\" bound=none profile=none key=none\n", &out), -EBADMSG);
    /* bad hex in id, unknown escape, unterminated quote */
    EXPECT_EQ_INT(ipc_parse_status(
        "vpad-status 1 slots=1\nslot=1 pad=\"p\" id=zzzz:028e version=0114 "
        "phys=\"x\" bound=none profile=none key=none\n", &out), -EBADMSG);
    EXPECT_EQ_INT(ipc_parse_status(
        "vpad-status 1 slots=1\nslot=1 pad=\"a\\qb\" id=045e:028e "
        "version=0114 phys=\"x\" bound=none profile=none key=none\n",
        &out), -EBADMSG);
    EXPECT_EQ_INT(ipc_parse_status(
        "vpad-status 1 slots=1\nslot=1 pad=\"unterminated id=045e:028e "
        "version=0114 phys=\"x\" bound=none profile=none key=none\n",
        &out), -EBADMSG);
    return 0;
}

/* --- server + client over AF_UNIX ------------------------------------------- */

/* Runs ipc_client_query in a forked child (it blocks until served) while
 * the parent drives ipc_server_serve; a nonblocking accept returns 0
 * instantly, so the loop just waits for the child to connect. Bounded to
 * avoid an infinite hang on a real bug. Returns 0 when the child got and
 * parsed the expected table. */
static int served_query_ok(const char *path, struct ipc_server *srv,
                           const struct vpad_status_snapshot *snap)
{
    pid_t pid = fork();
    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        char resp[VPAD_IPC_RESP_MAX];
        size_t len = 0u;
        if (ipc_client_query(path, "status\n", resp, sizeof(resp), &len) != 0) {
            _exit(1);
        }
        struct vpad_status_snapshot got;
        if (ipc_parse_status(resp, &got) != 0) {
            _exit(1);
        }
        _exit(cmp_snapshot(snap, &got) == 0 ? 0 : 1);
    }

    int status = -1;
    int spins = 0;
    while (waitpid(pid, &status, WNOHANG) == 0) {
        (void)ipc_server_serve(srv, snap, NULL);
        if (++spins > 50000) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            return -1;
        }
    }
    return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : 1;
}

static int test_socket_roundtrip(void)
{
    char dir[] = "/tmp/opencode/vpad-ipc-XXXXXX";
    if (make_tmpdir(dir, sizeof(dir)) != 0) {
        SKIP("cannot create a temp directory");
    }
    char path[256];
    sock_path(path, sizeof(path), dir, "daemon.sock");

    struct vpad_status_snapshot snap;
    make_snapshot(&snap);

    struct ipc_server srv;
    EXPECT_EQ_INT(ipc_server_open(&srv, path), 0);

    /* mode 0600 on the socket node (requirement: owner-only). */
    struct stat st;
    EXPECT_EQ_INT(stat(path, &st), 0);
    EXPECT_EQ_INT(st.st_mode & 0777u, 0600);

    /* Sequential clients get an identical, parseable table. */
    EXPECT_EQ_INT(served_query_ok(path, &srv, &snap), 0);
    EXPECT_EQ_INT(served_query_ok(path, &srv, &snap), 0);

    ipc_server_close(&srv);
    EXPECT_EQ_INT(access(path, F_OK), -1);   /* unlinked on close */
    rmdir(dir);
    return 0;
}

/* Drives serve() until the raw client fd has an answer to read. Needed
 * because a liveness-probe connect (from a rejected second daemon) can
 * leave a ghost connection in the accept queue that the next serve()
 * consumes first; the real client is answered on a later pass. */
static int serve_until_answered(int cfd, struct ipc_server *srv,
                                const struct vpad_status_snapshot *snap,
                                char *buf, size_t buf_size)
{
    for (int spin = 0; spin < 50000; spin++) {
        (void)ipc_server_serve(srv, snap, NULL);
        ssize_t r = recv(cfd, buf, buf_size - 1u, MSG_DONTWAIT);
        if (r > 0) {
            buf[r] = '\0';
            return (int)r;
        }
        if (r == 0) {
            return 0;
        }
        if (errno != EAGAIN && errno != EWOULDBLOCK) {
            return -1;
        }
    }
    return -1;
}

static int test_socket_errors(void)
{
    char dir[] = "/tmp/opencode/vpad-ipc-XXXXXX";
    if (make_tmpdir(dir, sizeof(dir)) != 0) {
        SKIP("cannot create a temp directory");
    }
    char path[256];
    struct vpad_status_snapshot snap;
    make_snapshot(&snap);

    /* No socket file at all: -ENOENT. */
    sock_path(path, sizeof(path), dir, "missing.sock");
    char resp[512];
    size_t len = 0u;
    EXPECT_EQ_INT(ipc_client_query(path, "status\n", resp, sizeof(resp), &len),
                  -ENOENT);

    /* Stale socket file (bound then closed without unlink): refused. */
    sock_path(path, sizeof(path), dir, "stale.sock");
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    EXPECT(strlen(path) <= VPAD_SOCKET_PATH_MAX);
    memcpy(addr.sun_path, path, strlen(path) + 1u);
    int lfd = socket(AF_UNIX, SOCK_STREAM, 0);
    EXPECT(lfd >= 0);
    EXPECT_EQ_INT(bind(lfd, (struct sockaddr *)&addr, sizeof(addr)), 0);
    close(lfd);                               /* deliberate leftover */
    EXPECT_EQ_INT(ipc_client_query(path, "status\n", resp, sizeof(resp), &len),
                  -ECONNREFUSED);

    /* The daemon recovers from the stale file and takes over. */
    struct ipc_server srv;
    EXPECT_EQ_INT(ipc_server_open(&srv, path), 0);

    /* A second daemon while the first is live: -EADDRINUSE. */
    struct ipc_server srv2;
    EXPECT_EQ_INT(ipc_server_open(&srv2, path), -EADDRINUSE);

    /* Malformed request: one error line, connection closed, daemon fine.
     * The request is queued in the socket buffer; serve() answers it
     * (possibly after consuming a ghost probe connection first). */
    int cfd = socket(AF_UNIX, SOCK_STREAM, 0);
    EXPECT(cfd >= 0);
    EXPECT_EQ_INT(connect(cfd, (struct sockaddr *)&addr, sizeof(addr)), 0);
    EXPECT(write(cfd, "bogus\n", 6) == 6);
    char line[64];
    EXPECT(serve_until_answered(cfd, &srv, &snap, line, sizeof(line)) > 0);
    EXPECT(strstr(line, "error bad-request\n") != NULL);
    close(cfd);

    /* Oversized request (no newline within the cap): rejected, daemon
     * keeps serving. */
    cfd = socket(AF_UNIX, SOCK_STREAM, 0);
    EXPECT(cfd >= 0);
    EXPECT_EQ_INT(connect(cfd, (struct sockaddr *)&addr, sizeof(addr)), 0);
    char flood[VPAD_IPC_REQ_MAX * 4];
    memset(flood, 'x', sizeof(flood));
    EXPECT(write(cfd, flood, sizeof(flood)) == (ssize_t)sizeof(flood));
    EXPECT(serve_until_answered(cfd, &srv, &snap, line, sizeof(line)) > 0);
    EXPECT(strstr(line, "error request-too-long\n") != NULL);
    close(cfd);

    /* Mid-request disconnect (partial line then EOF): no reply, no crash,
     * the next client still gets the table. */
    cfd = socket(AF_UNIX, SOCK_STREAM, 0);
    EXPECT(cfd >= 0);
    EXPECT_EQ_INT(connect(cfd, (struct sockaddr *)&addr, sizeof(addr)), 0);
    EXPECT(write(cfd, "stat", 4) == 4);
    close(cfd);
    EXPECT_EQ_INT(ipc_server_serve(&srv, &snap, NULL), 0);

    EXPECT_EQ_INT(served_query_ok(path, &srv, &snap), 0);

    ipc_server_close(&srv);
    rmdir(dir);
    return 0;
}

static int test_socket_nonsocket_leftover(void)
{
    char dir[] = "/tmp/opencode/vpad-ipc-XXXXXX";
    if (make_tmpdir(dir, sizeof(dir)) != 0) {
        SKIP("cannot create a temp directory");
    }
    char path[256];
    sock_path(path, sizeof(path), dir, "plain.sock");

    FILE *f = fopen(path, "w");
    EXPECT(f != NULL);
    fputs("not a socket", f);
    fclose(f);

    struct ipc_server srv;
    EXPECT_EQ_INT(ipc_server_open(&srv, path), 0);   /* replaced the file */
    ipc_server_close(&srv);
    EXPECT_EQ_INT(access(path, F_OK), -1);
    rmdir(dir);
    return 0;
}

static int test_path_limits(void)
{
    char long_path[VPAD_SOCKET_PATH_MAX + 64];
    memset(long_path, 'a', sizeof(long_path) - 1u);
    long_path[sizeof(long_path) - 1u] = '\0';

    struct ipc_server srv;
    EXPECT_EQ_INT(ipc_server_open(&srv, long_path), -ENAMETOOLONG);

    char resp[64];
    size_t len = 0u;
    EXPECT_EQ_INT(ipc_client_query(long_path, "status\n", resp, sizeof(resp),
                                   &len), -ENAMETOOLONG);
    return 0;
}

/* --- map lease (docs/ARCHITECTURE.md §4.6) --------------------------------- */

static int map_release_calls;
static int map_resume_calls;
static char map_last_path[256];

static int map_release_ok(void *ctx, const char *path)
{
    (void)ctx;
    map_release_calls++;
    snprintf(map_last_path, sizeof(map_last_path), "%s", path);
    return 0;
}

static int map_release_fail(void *ctx, const char *path)
{
    (void)ctx;
    (void)path;
    return -EIO;
}

static void map_resume(void *ctx, const char *path)
{
    (void)ctx;
    map_resume_calls++;
    snprintf(map_last_path, sizeof(map_last_path), "%s", path);
}

static void map_ops_reset(struct ipc_map_ops *ops, int (*release)(void *,
                                                                 const char *))
{
    map_release_calls = 0;
    map_resume_calls = 0;
    map_last_path[0] = '\0';
    memset(ops, 0, sizeof(*ops));
    ops->release = release;
    ops->resume = map_resume;
    ops->ctx = NULL;
}

static int connect_unix(const char *path)
{
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, path, strlen(path) + 1u);
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int test_map_lease(void)
{
    char dir[] = "/tmp/opencode/vpad-ipc-XXXXXX";
    if (make_tmpdir(dir, sizeof(dir)) != 0) {
        SKIP("cannot create a temp directory");
    }
    char path[256];
    sock_path(path, sizeof(path), dir, "map.sock");

    struct vpad_status_snapshot snap;
    make_snapshot(&snap);

    struct ipc_server srv;
    EXPECT_EQ_INT(ipc_server_open(&srv, path), 0);
    EXPECT_EQ_INT(ipc_server_lease_fd(&srv), -1);

    struct ipc_map_ops ops;
    map_ops_reset(&ops, map_release_ok);

    int cfd = connect_unix(path);
    EXPECT(cfd >= 0);
    EXPECT(write(cfd, "map /dev/input/eventX\n", 22) == 22);

    EXPECT_EQ_INT(ipc_server_serve(&srv, &snap, &ops), 1);
    EXPECT_EQ_INT(map_release_calls, 1);
    EXPECT(strcmp(map_last_path, "/dev/input/eventX") == 0);
    EXPECT(ipc_server_lease_fd(&srv) >= 0);

    char reply[32];
    ssize_t r = recv(cfd, reply, sizeof(reply) - 1u, 0);
    EXPECT(r > 0);
    reply[(r > 0) ? (size_t)r : 0u] = '\0';
    EXPECT(strcmp(reply, "ok\n") == 0);

    /* A second concurrent map is refused while the lease is held. */
    int cfd2 = connect_unix(path);
    EXPECT(cfd2 >= 0);
    EXPECT(write(cfd2, "map /dev/input/eventY\n", 22) == 22);
    EXPECT_EQ_INT(ipc_server_serve(&srv, &snap, &ops), 0);
    char reply2[64];
    ssize_t r2 = recv(cfd2, reply2, sizeof(reply2) - 1u, 0);
    EXPECT(r2 > 0);
    reply2[(r2 > 0) ? (size_t)r2 : 0u] = '\0';
    EXPECT(strstr(reply2, "error busy") != NULL);
    close(cfd2);

    /* The lease ends when the client closes: resume runs, fd freed. */
    close(cfd);
    EXPECT_EQ_INT(ipc_server_lease_event(&srv, &ops), 0);
    EXPECT_EQ_INT(map_resume_calls, 1);
    EXPECT(strcmp(map_last_path, "/dev/input/eventX") == 0);
    EXPECT_EQ_INT(ipc_server_lease_fd(&srv), -1);

    /* A status query still works after a lease cycle. */
    EXPECT_EQ_INT(served_query_ok(path, &srv, &snap), 0);

    ipc_server_close(&srv);
    rmdir(dir);
    return 0;
}

static int test_map_release_failure(void)
{
    char dir[] = "/tmp/opencode/vpad-ipc-XXXXXX";
    if (make_tmpdir(dir, sizeof(dir)) != 0) {
        SKIP("cannot create a temp directory");
    }
    char path[256];
    sock_path(path, sizeof(path), dir, "fail.sock");

    struct vpad_status_snapshot snap;
    make_snapshot(&snap);

    struct ipc_server srv;
    EXPECT_EQ_INT(ipc_server_open(&srv, path), 0);

    struct ipc_map_ops ops;
    map_ops_reset(&ops, map_release_fail);

    int cfd = connect_unix(path);
    EXPECT(cfd >= 0);
    EXPECT(write(cfd, "map /dev/input/eventZ\n", 22) == 22);
    EXPECT_EQ_INT(ipc_server_serve(&srv, &snap, &ops), 0);
    char reply[64];
    ssize_t r = recv(cfd, reply, sizeof(reply) - 1u, 0);
    EXPECT(r > 0);
    reply[(r > 0) ? (size_t)r : 0u] = '\0';
    EXPECT(strstr(reply, "error cannot-release") != NULL);
    EXPECT_EQ_INT(ipc_server_lease_fd(&srv), -1);
    close(cfd);

    /* A `map` request without map ops is a bad request. */
    int cfd3 = connect_unix(path);
    EXPECT(cfd3 >= 0);
    EXPECT(write(cfd3, "map /dev/input/eventZ\n", 22) == 22);
    EXPECT_EQ_INT(ipc_server_serve(&srv, &snap, NULL), 0);
    r = recv(cfd3, reply, sizeof(reply) - 1u, 0);
    EXPECT(r > 0);
    reply[(r > 0) ? (size_t)r : 0u] = '\0';
    EXPECT(strstr(reply, "error bad-request") != NULL);
    close(cfd3);

    ipc_server_close(&srv);
    rmdir(dir);
    return 0;
}

/* Drives the client helper end to end: a forked child takes the lease and
 * holds it until the parent signals, then closes it. */
static int test_map_client_helper(void)
{
    char dir[] = "/tmp/opencode/vpad-ipc-XXXXXX";
    if (make_tmpdir(dir, sizeof(dir)) != 0) {
        SKIP("cannot create a temp directory");
    }
    char path[256];
    sock_path(path, sizeof(path), dir, "client.sock");

    struct vpad_status_snapshot snap;
    make_snapshot(&snap);

    struct ipc_server srv;
    EXPECT_EQ_INT(ipc_server_open(&srv, path), 0);

    struct ipc_map_ops ops;
    map_ops_reset(&ops, map_release_ok);

    int go[2];
    EXPECT_EQ_INT(pipe(go), 0);
    pid_t pid = fork();
    EXPECT(pid >= 0);
    if (pid == 0) {
        close(go[1]);
        int lfd = -1;
        if (ipc_client_map_begin(path, "/dev/input/eventQ", &lfd) != 0) {
            _exit(1);
        }
        char c;
        if (read(go[0], &c, 1) != 1)       /* wait for the parent */
            _exit(2);
        ipc_client_map_end(lfd);
        _exit(0);
    }
    close(go[0]);

    bool leased = false;
    int status = -1;
    for (int spin = 0; spin < 50000 && !leased; spin++) {
        if (ipc_server_serve(&srv, &snap, &ops) == 1) {
            leased = true;
        }
    }
    EXPECT(leased);
    EXPECT_EQ_INT(ipc_server_lease_fd(&srv) >= 0, 1);
    EXPECT_EQ_INT(map_release_calls, 1);

    EXPECT(write(go[1], "x", 1) == 1);
    close(go[1]);
    EXPECT(waitpid(pid, &status, 0) == pid);
    EXPECT(WIFEXITED(status) && WEXITSTATUS(status) == 0);

    EXPECT_EQ_INT(ipc_server_lease_event(&srv, &ops), 0);
    EXPECT_EQ_INT(map_resume_calls, 1);

    /* Client-side error mapping: no daemon */
    int lfd = -123;
    EXPECT(ipc_client_map_begin(path, "not-absolute", &lfd) == -EINVAL);
    EXPECT_EQ_INT(lfd, -123);
    char missing[256];
    sock_path(missing, sizeof(missing), dir, "nope.sock");
    EXPECT_EQ_INT(ipc_client_map_begin(missing, "/dev/input/eventQ", &lfd),
                  -ENOENT);

    ipc_server_close(&srv);
    rmdir(dir);
    return 0;
}

void suite_ipc(void)
{
    RUN(test_parse_request);
    RUN(test_status_roundtrip);
    RUN(test_status_format_small);
    RUN(test_status_parse_errors);
    RUN(test_socket_roundtrip);
    RUN(test_socket_errors);
    RUN(test_socket_nonsocket_leftover);
    RUN(test_path_limits);
    RUN(test_map_lease);
    RUN(test_map_release_failure);
    RUN(test_map_client_helper);
}
