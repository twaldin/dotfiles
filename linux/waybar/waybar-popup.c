/*
 * waybar-popup: native Void Ink dropdowns for Waybar on Niri.
 *
 *   waybar-popup system|audio|network|bluetooth|media|calendar
 *
 * Only one popup runs at a time. The running instance listens on a per-user
 * Unix socket, $XDG_RUNTIME_DIR/waybar-popup.sock; running the same mode again
 * asks it to close and a different mode replaces it. No PID is stored or
 * signalled. Esc, or a click anywhere below the bar, closes it. Every command
 * runs from an argv array through GSubprocess with a deadline, so no device,
 * SSID, password or track name ever reaches a shell or a process listing.
 *
 * Build: linux/waybar/build-popup.sh
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/un.h>
#include <unistd.h>

#include <glib-unix.h>
#include <gtk/gtk.h>
#include <gtk4-layer-shell.h>

#define BAR_GAP 38   /* 32px bar + 6px gap */
#define EDGE_GAP 10
#define TICK_MS 1500
#define FAN_CONTROL_URL "http://127.0.0.1:11987"

typedef enum { MODE_SYSTEM, MODE_AUDIO, MODE_NETWORK, MODE_BLUETOOTH, MODE_MEDIA, MODE_CALENDAR, MODE_COUNT } Mode;

static const char *const mode_names[MODE_COUNT] = {"system", "audio", "network", "bluetooth", "media", "calendar"};

static const char CSS[] =
    "* { all: unset; font-family: \"JetBrainsMono Nerd Font\", monospace; font-size: 12px; color: #f2f2f2; }"
    "window.popup { background: transparent; }"
    /* GTK never maps a window with nothing to draw; 1/255 alpha is invisible but gives the catcher a buffer. */
    "window.catcher { background: rgba(0, 0, 0, 0.004); }"
    ".card { background: #0a0a0a; border: 1px solid #262626; border-radius: 10px; padding: 12px 14px; }"
    ".heading { font-size: 13px; font-weight: bold; }"
    ".key { color: #808080; }"
    ".dim { color: #4a4a4a; }"
    ".primary { font-weight: bold; }"
    ".ok { color: #4ade80; }"
    ".warn { color: #fbbf24; }"
    ".bad { color: #f87171; }"
    ".clock { font-size: 13px; }"
    "separator { min-height: 1px; background: #262626; margin: 3px 0; }"
    "progressbar trough { min-width: 1px; min-height: 3px; background: #262626; border-radius: 2px; }"
    "progressbar progress { min-height: 3px; background: #e5e5e5; border-radius: 2px; }"
    "progressbar.warn progress { background: #fbbf24; }"
    "progressbar.bad progress { background: #f87171; }"
    "button.btn { background: #171717; border: 1px solid #2c2c2c; border-radius: 4px; padding: 4px 10px; }"
    "button.btn:hover { background: #262626; }"
    "button.btn:active { background: #2c2c2c; }"
    "button.btn:disabled, button.btn:disabled label { color: #4a4a4a; }"
    "button.item { border: 1px solid transparent; border-radius: 4px; padding: 4px 6px; }"
    "button.item:hover { background: #171717; border-color: #2c2c2c; }"
    "button.item:active { background: #262626; }"
    "scale { padding: 6px 7px; }"
    "scale trough { min-width: 40px; min-height: 4px; background: #171717; border: 1px solid #2c2c2c; border-radius: 3px; }"
    "scale highlight { min-height: 4px; background: #e5e5e5; border-radius: 3px; }"
    "scale slider { min-width: 12px; min-height: 12px; margin: -5px; background: #f2f2f2; border: 1px solid #2c2c2c; border-radius: 7px; }"
    "scale:disabled highlight, scale:disabled slider { background: #2c2c2c; }"
    "switch { min-width: 32px; min-height: 16px; padding: 1px; background: #171717; border: 1px solid #2c2c2c; border-radius: 10px; }"
    "switch:checked { background: #e5e5e5; border-color: #e5e5e5; }"
    "switch slider { min-width: 16px; min-height: 16px; background: #808080; border-radius: 8px; }"
    "switch:checked slider { background: #000000; }"
    "switch:disabled { background: #0a0a0a; }"
    "switch image { opacity: 0; }"
    "entry, passwordentry { background: #171717; border: 1px solid #2c2c2c; border-radius: 4px; padding: 4px 8px; caret-color: #f2f2f2; }"
    "passwordentry:focus-within { border-color: #4a4a4a; }"
    "passwordentry image { color: #808080; }"
    "calendar header { padding-bottom: 6px; }"
    "calendar header label { font-weight: bold; padding: 0 4px; }"
    "calendar header button { color: #808080; border: 1px solid transparent; border-radius: 4px; padding: 2px 6px; }"
    "calendar header button:hover { color: #f2f2f2; background: #171717; border-color: #2c2c2c; }"
    "calendar grid label { padding: 4px 6px; border: 1px solid transparent; border-radius: 4px; }"
    "calendar grid label.day-name { color: #808080; }"
    "calendar grid label.day-number.other-month { color: #4a4a4a; }"
    "calendar grid label.day-number.today { background: #171717; border-color: #2c2c2c; }"
    "calendar grid label.day-number:selected { background: #e5e5e5; border-color: #e5e5e5; color: #000000; }";

static Mode mode;
static GMainLoop *loop;
static GCancellable *app_cancel; /* cancelled on shutdown so no D-Bus reply outlives the popup */
static gboolean closing;
static guint tick_src, delta_src;
static char *audio_helper;
static gboolean was_active;
static void (*refresh_fn)(void);

static void refresh(void)
{
    if (refresh_fn)
        refresh_fn();
}

static void popup_quit(void)
{
    closing = TRUE;
    if (loop)
        g_main_loop_quit(loop);
}

/* ---------- single instance: per-user control socket ---------- */

/* The running popup listens on $XDG_RUNTIME_DIR/waybar-popup.sock. A second invocation connects, sends the mode it
 * was asked for and reads which one is showing: the same mode means "toggle closed"; anything else means the old
 * popup quits and this one takes over once the old connection closes. Only same-user peers are served. */

#define CTL_REPLY_MS 5000
#define CTL_HANDOVER_MS 3000

typedef enum { TAKE_SHOW, TAKE_TOGGLED, TAKE_FAIL } Take;
typedef enum { CTL_SAME, CTL_GONE, CTL_STUCK } CtlResult;

typedef struct {
    int fd;
    guint src, timer;
    char buf[32];
    size_t len;
} Ctl;

static char *sock_path;
static int listen_fd = -1;
static guint listen_src;
static dev_t sock_dev;
static ino_t sock_ino;
static GSList *ctl_conns; /* peers we answered; the kernel closes them when this process exits */

static gboolean owned_by_me(const struct stat *st)
{
    return st->st_uid == getuid();
}

static gboolean peer_is_me(int fd)
{
    struct ucred cred;
    socklen_t len = sizeof cred;

    return getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) == 0 && cred.uid == getuid();
}

/* $XDG_RUNTIME_DIR, but only a real directory (not a symlink) that this user owns and nobody else can write. */
static char *runtime_dir(void)
{
    const char *dir = g_getenv("XDG_RUNTIME_DIR");
    struct stat st;

    if (!dir || !g_path_is_absolute(dir) || lstat(dir, &st) != 0 || !S_ISDIR(st.st_mode) || !owned_by_me(&st) ||
        (st.st_mode & (S_IWGRP | S_IWOTH)))
        return NULL;
    return g_strdup(dir);
}

static gboolean ctl_addr(struct sockaddr_un *addr, const char *path)
{
    memset(addr, 0, sizeof *addr);
    addr->sun_family = AF_UNIX;
    if (strlen(path) >= sizeof addr->sun_path)
        return FALSE;
    g_strlcpy(addr->sun_path, path, sizeof addr->sun_path);
    return TRUE;
}

static void ctl_free(Ctl *c)
{
    if (c->src)
        g_source_remove(c->src);
    if (c->timer)
        g_source_remove(c->timer);
    close(c->fd);
    ctl_conns = g_slist_remove(ctl_conns, c);
    g_free(c);
}

static gboolean ctl_expire(gpointer p)
{
    Ctl *c = p;
    c->timer = 0;
    ctl_free(c);
    return G_SOURCE_REMOVE;
}

/* Reads one request line (the wanted mode), answers with the mode on screen and starts shutting down. */
static gboolean ctl_read(gint fd, GIOCondition cond, gpointer p)
{
    Ctl *c = p;
    ssize_t n = read(fd, c->buf + c->len, sizeof c->buf - 1 - c->len);
    char *nl;
    char reply[32];
    gboolean known = FALSE;

    (void)cond;
    if (n > 0)
        c->len += (size_t)n;
    else if (n == 0 || (errno != EAGAIN && errno != EINTR)) {
        c->src = 0;
        ctl_free(c);
        return G_SOURCE_REMOVE;
    }
    nl = memchr(c->buf, '\n', c->len);
    if (!nl && c->len < sizeof c->buf - 1)
        return G_SOURCE_CONTINUE;
    if (nl) {
        *nl = '\0';
        for (int i = 0; i < MODE_COUNT; i++)
            known |= strcmp(c->buf, mode_names[i]) == 0;
    }
    if (!known) {
        c->src = 0;
        ctl_free(c);
        return G_SOURCE_REMOVE;
    }
    snprintf(reply, sizeof reply, "%s\n", closing ? "closing" : mode_names[mode]);
    if (send(fd, reply, strlen(reply), MSG_NOSIGNAL) < 0) {
        c->src = 0;
        ctl_free(c);
        return G_SOURCE_REMOVE;
    }
    c->src = 0;
    if (c->timer) {
        g_source_remove(c->timer);
        c->timer = 0;
    }
    popup_quit();
    return G_SOURCE_REMOVE; /* the fd stays open so the peer sees EOF only when this process is gone */
}

static gboolean ctl_accept(gint fd, GIOCondition cond, gpointer d)
{
    int conn = accept4(fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
    Ctl *c;

    (void)cond;
    (void)d;
    if (conn < 0)
        return G_SOURCE_CONTINUE;
    if (!peer_is_me(conn)) {
        close(conn);
        return G_SOURCE_CONTINUE;
    }
    c = g_new0(Ctl, 1);
    c->fd = conn;
    c->src = g_unix_fd_add(conn, G_IO_IN | G_IO_HUP | G_IO_ERR, ctl_read, c);
    c->timer = g_timeout_add_seconds(2, ctl_expire, c); /* a peer that never sends its request is dropped */
    ctl_conns = g_slist_prepend(ctl_conns, c);
    return G_SOURCE_CONTINUE;
}

static gboolean ctl_listen(const struct sockaddr_un *addr)
{
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    mode_t old_umask;
    struct stat st;
    int err;

    if (fd < 0)
        return FALSE;
    old_umask = umask(0177);
    if (bind(fd, (const struct sockaddr *)addr, sizeof *addr) != 0 || listen(fd, 8) != 0) {
        err = errno;
        umask(old_umask);
        close(fd);
        errno = err;
        return FALSE;
    }
    umask(old_umask);
    if (lstat(sock_path, &st) != 0 || !S_ISSOCK(st.st_mode) || !owned_by_me(&st)) {
        close(fd);
        errno = EIO;
        return FALSE;
    }
    listen_fd = fd;
    sock_dev = st.st_dev;
    sock_ino = st.st_ino;
    listen_src = g_unix_fd_add(fd, G_IO_IN, ctl_accept, NULL);
    return TRUE;
}

/* Waits until fd is readable or the monotonic deadline (µs) passes. */
static gboolean ctl_readable(int fd, gint64 deadline)
{
    for (;;) {
        gint64 left = (deadline - g_get_monotonic_time() + 999) / 1000;
        struct pollfd pfd = {.fd = fd, .events = POLLIN};
        int r;

        if (left <= 0)
            return FALSE;
        r = poll(&pfd, 1, (int)left);
        if (r > 0)
            return TRUE;
        if (r < 0 && errno != EINTR)
            return FALSE;
    }
}

/* Asks the popup behind fd to close. CTL_SAME: it was showing our mode. CTL_GONE: it showed another mode (or was
 * already closing) and its end is now closed. CTL_STUCK: it neither answered nor exited in time. */
static CtlResult ctl_exchange(int fd)
{
    char req[32], reply[32] = "";
    size_t len = 0;
    char *nl;
    gint64 deadline = g_get_monotonic_time() + (gint64)CTL_REPLY_MS * 1000;
    int n = snprintf(req, sizeof req, "%s\n", mode_names[mode]);

    if (send(fd, req, (size_t)n, MSG_NOSIGNAL) != n)
        return errno == EPIPE || errno == ECONNRESET ? CTL_GONE : CTL_STUCK;
    while (!memchr(reply, '\n', len) && len < sizeof reply - 1) {
        ssize_t r;
        if (!ctl_readable(fd, deadline))
            return CTL_STUCK;
        r = read(fd, reply + len, sizeof reply - 1 - len);
        if (r == 0)
            return CTL_GONE;
        if (r < 0 && errno != EAGAIN && errno != EINTR)
            return CTL_GONE;
        if (r > 0)
            len += (size_t)r;
    }
    reply[len] = '\0';
    nl = strchr(reply, '\n');
    if (nl)
        *nl = '\0';
    if (strcmp(reply, mode_names[mode]) == 0)
        return CTL_SAME;

    deadline = g_get_monotonic_time() + (gint64)CTL_HANDOVER_MS * 1000;
    for (;;) {
        char sink[32];
        ssize_t r;
        if (!ctl_readable(fd, deadline))
            return CTL_STUCK;
        r = read(fd, sink, sizeof sink);
        if (r == 0 || (r < 0 && errno != EAGAIN && errno != EINTR))
            return CTL_GONE;
    }
}

/* Runs with the instance lock held. */
static Take take_locked(void)
{
    struct sockaddr_un addr;

    if (!ctl_addr(&addr, sock_path)) {
        fprintf(stderr, "waybar-popup: control socket path is too long\n");
        return TAKE_FAIL;
    }
    for (int attempt = 0; attempt < 10; attempt++) {
        struct stat st;
        int fd, err;

        /* Never connect to, or send a byte over, anything that is not a socket this user owns. */
        if (lstat(sock_path, &st) != 0) {
            if (errno != ENOENT)
                return TAKE_FAIL;
            if (ctl_listen(&addr))
                return TAKE_SHOW;
            if (errno != EADDRINUSE)
                return TAKE_FAIL;
            continue;
        }
        if (!S_ISSOCK(st.st_mode) || !owned_by_me(&st)) {
            fprintf(stderr, "waybar-popup: %s is not a socket you own; leaving it alone\n", sock_path);
            return TAKE_FAIL;
        }
        fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (fd < 0)
            return TAKE_FAIL;
        if (connect(fd, (const struct sockaddr *)&addr, sizeof addr) == 0) {
            CtlResult r = peer_is_me(fd) ? ctl_exchange(fd) : CTL_STUCK;
            close(fd);
            if (r == CTL_SAME)
                return TAKE_TOGGLED;
            if (r == CTL_STUCK) {
                fprintf(stderr, "waybar-popup: the running popup did not answer\n");
                return TAKE_FAIL;
            }
            continue; /* it is gone: bind the socket for this mode */
        }
        err = errno;
        close(fd);
        if (err == EAGAIN) {
            g_usleep(50000);
            continue;
        }
        if (err == ECONNREFUSED) { /* nobody listens: remove the socket a crashed popup left behind */
            struct stat now;
            if (lstat(sock_path, &now) == 0) {
                if (!S_ISSOCK(now.st_mode) || !owned_by_me(&now) || now.st_ino != st.st_ino ||
                    now.st_dev != st.st_dev)
                    return TAKE_FAIL;
                unlink(sock_path);
            }
        } else if (err != ENOENT) {
            return TAKE_FAIL;
        }
        if (ctl_listen(&addr))
            return TAKE_SHOW;
        if (errno != EADDRINUSE)
            return TAKE_FAIL;
    }
    return TAKE_FAIL;
}

static Take instance_take(void)
{
    char *dir = runtime_dir(), *lock_path;
    struct stat st;
    Take result;
    int lock;

    if (!dir) {
        fprintf(stderr, "waybar-popup: XDG_RUNTIME_DIR must be a directory you own\n");
        return TAKE_FAIL;
    }
    sock_path = g_build_filename(dir, "waybar-popup.sock", NULL);
    lock_path = g_build_filename(dir, "waybar-popup.lock", NULL);
    g_free(dir);
    /* The lock only serialises start-up so two new popups cannot both replace a stale socket. */
    lock = open(lock_path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    g_free(lock_path);
    if (lock < 0 || fstat(lock, &st) != 0 || !S_ISREG(st.st_mode) || !owned_by_me(&st) || flock(lock, LOCK_EX) != 0) {
        perror("waybar-popup: instance lock");
        if (lock >= 0)
            close(lock);
        return TAKE_FAIL;
    }
    result = take_locked();
    close(lock);
    return result;
}

/* Stops listening and removes the socket, but only if it is still the one we created. */
static void instance_release(void)
{
    struct stat st;

    if (listen_src) {
        g_source_remove(listen_src);
        listen_src = 0;
    }
    if (listen_fd < 0)
        return;
    if (lstat(sock_path, &st) == 0 && S_ISSOCK(st.st_mode) && st.st_dev == sock_dev && st.st_ino == sock_ino)
        unlink(sock_path);
    close(listen_fd);
    listen_fd = -1;
}

/* ---------- bounded async subprocesses ---------- */

#define RUN_MAX_OUT (64 * 1024)

typedef void (*RunDone)(char *out, gpointer data); /* out is NULL when the command failed */

typedef struct {
    RunDone done;
    gpointer data;
    GSubprocess *proc;
    GInputStream *in; /* stdout pipe, owned by proc; NULL when the output is discarded */
    GString *out;
    guint timer;
    gboolean failed;
} Run;

static GHashTable *runs; /* every in-flight Run; runs_kill() reaps them on shutdown */

static gboolean run_expired(gpointer p)
{
    Run *run = p;
    run->timer = 0;
    g_subprocess_force_exit(run->proc);
    return G_SOURCE_REMOVE;
}

static void run_exited(GObject *src, GAsyncResult *res, gpointer p)
{
    Run *run = p;
    char *out = NULL;

    if (!g_subprocess_wait_finish(G_SUBPROCESS(src), res, NULL))
        run->failed = TRUE;
    if (run->timer)
        g_source_remove(run->timer);
    g_hash_table_remove(runs, run);
    if (run->done) {
        if (!run->failed && g_subprocess_get_successful(run->proc))
            out = g_utf8_make_valid(run->out->str, (gssize)run->out->len);
        run->done(out, run->data);
        g_free(out);
    }
    if (run->out)
        g_string_free(run->out, TRUE);
    g_object_unref(run->proc);
    g_free(run);
}

static void run_read(Run *run);

static void run_chunk(GObject *src, GAsyncResult *res, gpointer p)
{
    Run *run = p;
    GBytes *bytes = g_input_stream_read_bytes_finish(G_INPUT_STREAM(src), res, NULL);
    gsize n = 0;

    if (!bytes) {
        run->failed = TRUE;
    } else {
        n = g_bytes_get_size(bytes);
        g_string_append_len(run->out, g_bytes_get_data(bytes, NULL), (gssize)n);
        g_bytes_unref(bytes);
        if (run->out->len > RUN_MAX_OUT) { /* runaway output: give up on the command */
            run->failed = TRUE;
            g_subprocess_force_exit(run->proc);
        }
    }
    if (n && !run->failed)
        run_read(run);
    else
        g_subprocess_wait_async(run->proc, NULL, run_exited, run);
}

static void run_read(Run *run)
{
    g_input_stream_read_bytes_async(run->in, 4096, G_PRIORITY_DEFAULT, NULL, run_chunk, run);
}

static void run_start(const char *const *argv, guint timeout_ms, RunDone done, gpointer data, gboolean c_locale)
{
    GSubprocessLauncher *launcher = g_subprocess_launcher_new(
        G_SUBPROCESS_FLAGS_STDERR_SILENCE | (done ? G_SUBPROCESS_FLAGS_STDOUT_PIPE : G_SUBPROCESS_FLAGS_STDOUT_SILENCE));
    GSubprocess *proc;
    Run *run;

    if (c_locale)
        g_subprocess_launcher_setenv(launcher, "LC_ALL", "C", TRUE);
    proc = g_subprocess_launcher_spawnv(launcher, argv, NULL);
    g_object_unref(launcher);
    if (!proc) {
        if (done)
            done(NULL, data);
        return;
    }
    if (!runs)
        runs = g_hash_table_new(NULL, NULL);
    run = g_new0(Run, 1);
    run->done = done;
    run->data = data;
    run->proc = proc;
    g_hash_table_add(runs, run);
    run->timer = g_timeout_add(timeout_ms, run_expired, run);
    if (done) {
        run->in = g_subprocess_get_stdout_pipe(proc);
        run->out = g_string_new(NULL);
        run_read(run);
    } else {
        g_subprocess_wait_async(proc, NULL, run_exited, run);
    }
}

/* Runs argv without a shell; kills it after timeout_ms and caps its output at 64 KiB. done may be NULL. */
static void run_argv(const char *const *argv, guint timeout_ms, RunDone done, gpointer data)
{
    run_start(argv, timeout_ms, done, data, FALSE);
}

/* Same with LC_ALL=C, for tools whose output or event lines we parse (nmcli, the pactl-backed audio helper). */
static void run_c(const char *const *argv, guint timeout_ms, RunDone done, gpointer data)
{
    run_start(argv, timeout_ms, done, data, TRUE);
}

/* Starts argv fully detached from the popup: it is not tracked, so closing the popup never kills it. */
static void run_detached(const char *const *argv)
{
    GSubprocess *proc = g_subprocess_newv(
        argv, G_SUBPROCESS_FLAGS_STDOUT_SILENCE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL);

    if (proc)
        g_object_unref(proc);
}

typedef struct {
    GCancellable *cancel;
    gint done;
} Watchdog;

/* Cancels the shutdown wait after one second, or returns as soon as the waits are over. */
static gpointer watchdog_run(gpointer p)
{
    Watchdog *wd = p;

    for (int i = 0; i < 100 && !g_atomic_int_get(&wd->done); i++)
        g_usleep(10000);
    if (!g_atomic_int_get(&wd->done))
        g_cancellable_cancel(wd->cancel);
    return NULL;
}

/* Force-terminates every helper still running, then waits on each GSubprocess (at most a second in total) so none
 * outlives the popup even if main returns right away. Helpers are never signalled by PID. */
static void runs_kill(void)
{
    GHashTableIter it;
    gpointer key;
    Watchdog wd = {g_cancellable_new(), 0};
    GThread *thread;

    if (!runs || !g_hash_table_size(runs)) {
        g_object_unref(wd.cancel);
        return;
    }
    g_hash_table_iter_init(&it, runs);
    while (g_hash_table_iter_next(&it, &key, NULL)) {
        Run *run = key;
        if (run->timer) {
            g_source_remove(run->timer);
            run->timer = 0;
        }
        g_subprocess_force_exit(run->proc);
    }
    thread = g_thread_new("waybar-popup-wait", watchdog_run, &wd);
    g_hash_table_iter_init(&it, runs);
    while (g_hash_table_iter_next(&it, &key, NULL))
        g_subprocess_wait(((Run *)key)->proc, wd.cancel, NULL);
    g_atomic_int_set(&wd.done, 1);
    g_thread_join(thread);
    g_object_unref(wd.cancel);
}

static void after_action(char *out, gpointer data)
{
    (void)out;
    (void)data;
    refresh();
}

/* ---------- small helpers ---------- */

static gboolean read_text(const char *path, char **out)
{
    return g_file_get_contents(path, out, NULL, NULL);
}

static gboolean read_u64(const char *path, guint64 *v)
{
    char *s = NULL;
    if (!read_text(path, &s))
        return FALSE;
    *v = g_ascii_strtoull(s, NULL, 10);
    g_free(s);
    return TRUE;
}

static gboolean parse_num(const char *s, double *v)
{
    char *end = NULL;
    if (!s)
        return FALSE;
    *v = g_ascii_strtod(s, &end);
    return end != s;
}

/* Splits one `nmcli -t` line on unescaped colons. */
static GPtrArray *nm_fields(const char *line)
{
    GPtrArray *f = g_ptr_array_new_with_free_func(g_free);
    GString *cur = g_string_new(NULL);

    for (const char *p = line; *p; p++) {
        if (*p == '\\' && p[1]) {
            g_string_append_c(cur, *++p);
        } else if (*p == ':') {
            g_ptr_array_add(f, g_string_free(cur, FALSE));
            cur = g_string_new(NULL);
        } else {
            g_string_append_c(cur, *p);
        }
    }
    g_ptr_array_add(f, g_string_free(cur, FALSE));
    return f;
}

static char *fmt_rate(double bytes_per_s)
{
    if (bytes_per_s >= 1e9)
        return g_strdup_printf("%.1f GB/s", bytes_per_s / 1e9);
    if (bytes_per_s >= 1e6)
        return g_strdup_printf("%.1f MB/s", bytes_per_s / 1e6);
    if (bytes_per_s >= 1e3)
        return g_strdup_printf("%.0f KB/s", bytes_per_s / 1e3);
    return g_strdup_printf("%.0f B/s", bytes_per_s);
}

/* ---------- widgets ---------- */

static void add(GtkWidget *box, GtkWidget *child)
{
    gtk_box_append(GTK_BOX(box), child);
}

static GtkWidget *hbox(int spacing)
{
    return gtk_box_new(GTK_ORIENTATION_HORIZONTAL, spacing);
}

static GtkWidget *vbox(int spacing)
{
    return gtk_box_new(GTK_ORIENTATION_VERTICAL, spacing);
}

static GtkWidget *label_new(const char *text, const char *cls)
{
    GtkWidget *l = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    if (cls)
        gtk_widget_add_css_class(l, cls);
    return l;
}

static void ellipsize(GtkWidget *label, int chars)
{
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(label), chars);
}

static void set_text(GtkWidget *label, const char *text)
{
    if (!text)
        text = "";
    if (strcmp(gtk_label_get_text(GTK_LABEL(label)), text) != 0)
        gtk_label_set_text(GTK_LABEL(label), text);
}

/* Sets a label and hides it while empty. */
static void set_optional(GtkWidget *label, const char *text)
{
    set_text(label, text);
    gtk_widget_set_visible(label, text && *text);
}

static void set_class(GtkWidget *w, const char *cls, gboolean on)
{
    if (on)
        gtk_widget_add_css_class(w, cls);
    else
        gtk_widget_remove_css_class(w, cls);
}

static void clear_box(GtkWidget *box)
{
    GtkWidget *c;
    while ((c = gtk_widget_get_first_child(box)))
        gtk_box_remove(GTK_BOX(box), c);
}

static GtkWidget *divider(GtkWidget *parent)
{
    GtkWidget *d = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
    add(parent, d);
    return d;
}

/* Heading row: bold title on the left, muted detail on the right. */
static GtkWidget *heading(GtkWidget *parent, const char *title, int detail_chars)
{
    GtkWidget *row = hbox(8), *h = label_new(title, "heading"), *detail = label_new("", "key");

    gtk_widget_set_hexpand(h, TRUE);
    gtk_label_set_xalign(GTK_LABEL(detail), 1);
    ellipsize(detail, detail_chars);
    add(row, h);
    add(row, detail);
    add(parent, row);
    return detail;
}

typedef struct {
    GtkWidget *key, *detail, *value;
} Row;

/* Key on the left; optional muted detail and a value on the right. */
static Row row_new(GtkWidget *parent, const char *key)
{
    Row r;
    GtkWidget *row = hbox(8);

    r.key = label_new(key, "key");
    gtk_widget_set_hexpand(r.key, TRUE);
    r.detail = label_new("", "key");
    gtk_widget_set_visible(r.detail, FALSE);
    r.value = label_new("--", NULL);
    gtk_label_set_xalign(GTK_LABEL(r.value), 1);
    add(row, r.key);
    add(row, r.detail);
    add(row, r.value);
    add(parent, row);
    return r;
}

static GtkWidget *meter_new(GtkWidget *parent)
{
    GtkWidget *m = gtk_progress_bar_new();
    gtk_widget_add_css_class(m, "meter");
    add(parent, m);
    return m;
}

static void meter_set(GtkWidget *m, double frac, double warn, double bad)
{
    frac = CLAMP(frac, 0.0, 1.0);
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(m), frac);
    set_class(m, "bad", frac >= bad);
    set_class(m, "warn", frac >= warn && frac < bad);
}

static GtkWidget *button_new(const char *text, GCallback cb, gpointer data)
{
    GtkWidget *b = gtk_button_new_with_label(text);
    gtk_widget_add_css_class(b, "btn");
    g_signal_connect(b, "clicked", cb, data);
    return b;
}

/* A label with a switch on the right. */
static GtkWidget *switch_row(GtkWidget *parent, const char *text)
{
    GtkWidget *row = hbox(8), *l = label_new(text, NULL), *sw = gtk_switch_new();

    gtk_widget_set_hexpand(l, TRUE);
    gtk_widget_set_valign(sw, GTK_ALIGN_CENTER);
    add(row, l);
    add(row, sw);
    add(parent, row);
    return sw;
}

/* A selectable list row: filled dot when selected, hollow otherwise. */
static GtkWidget *choice_new(const char *text, gboolean selected)
{
    GtkWidget *b = gtk_button_new(), *row = hbox(8);
    GtkWidget *dot = label_new(selected ? "●" : "○", selected ? NULL : "dim");
    GtkWidget *name = label_new(text, NULL);

    gtk_widget_add_css_class(b, "item");
    ellipsize(name, 34);
    gtk_widget_set_hexpand(name, TRUE);
    add(row, dot);
    add(row, name);
    gtk_button_set_child(GTK_BUTTON(b), row);
    return b;
}

/* ---------- system ---------- */

static struct {
    GtkWidget *chip, *cpu_m, *mem_m, *disk_m, *gpu_name, *gpu_m, *vram_m;
    Row cpu, load, mem, disk, disk_free, gpu, vram, fan;
    guint64 prev_total, prev_idle;
    char *temp_path;
    gboolean gpu_busy;
} sys;

static char *cpu_model(void)
{
    char *info = NULL, *model = NULL;

    if (read_text("/proc/cpuinfo", &info)) {
        char *line = strstr(info, "model name");
        char *colon = line ? strchr(line, ':') : NULL;
        if (colon) {
            char *end = strchr(colon, '\n');
            char *raw = g_strstrip(g_strndup(colon + 1, end ? (gsize)(end - colon - 1) : strlen(colon + 1)));
            GRegex *re = g_regex_new("^(AMD|Intel) |\\((R|TM)\\)|Core ?(?=i\\d)| \\d+-Core Processor.*$| CPU @.*$| Processor$",
                                     0, 0, NULL);
            model = g_regex_replace_literal(re, raw, -1, 0, "", 0, NULL);
            g_strstrip(model);
            g_regex_unref(re);
            g_free(raw);
        }
    }
    g_free(info);
    return model ? model : g_strdup("CPU");
}

/* Package temperature input of the CPU sensor driver, if any. */
static char *cpu_temp_path(void)
{
    static const char *const drivers[] = {"k10temp", "zenpower", "coretemp", NULL};
    static const char *const labels[] = {"Tctl", "Tdie", "Package id 0", NULL};
    GDir *dir = g_dir_open("/sys/class/hwmon", 0, NULL);
    const char *entry;
    char *found = NULL;

    while (dir && !found && (entry = g_dir_read_name(dir))) {
        char *name_path = g_build_filename("/sys/class/hwmon", entry, "name", NULL), *name = NULL;
        if (read_text(name_path, &name) && g_strv_contains(drivers, g_strstrip(name))) {
            for (int i = 1; i <= 16 && !found; i++) {
                char *lp = g_strdup_printf("/sys/class/hwmon/%s/temp%d_label", entry, i), *label = NULL;
                if (read_text(lp, &label) && g_strv_contains(labels, g_strstrip(label)))
                    found = g_strdup_printf("/sys/class/hwmon/%s/temp%d_input", entry, i);
                g_free(label);
                g_free(lp);
            }
            if (!found)
                found = g_strdup_printf("/sys/class/hwmon/%s/temp1_input", entry);
        }
        g_free(name);
        g_free(name_path);
    }
    if (dir)
        g_dir_close(dir);
    return found;
}

static gboolean read_cpu(guint64 *total, guint64 *idle)
{
    char *stat = NULL;
    guint64 v[8] = {0};
    int n = 0;

    if (!read_text("/proc/stat", &stat))
        return FALSE;
    n = sscanf(stat, "cpu %" G_GUINT64_FORMAT " %" G_GUINT64_FORMAT " %" G_GUINT64_FORMAT " %" G_GUINT64_FORMAT
                     " %" G_GUINT64_FORMAT " %" G_GUINT64_FORMAT " %" G_GUINT64_FORMAT " %" G_GUINT64_FORMAT,
               &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]);
    g_free(stat);
    if (n < 4)
        return FALSE;
    *idle = v[3] + v[4];
    *total = 0;
    for (int i = 0; i < 8; i++)
        *total += v[i];
    return TRUE;
}

static void sys_gpu_done(char *out, gpointer data)
{
    (void)data;
    sys.gpu_busy = FALSE;
    char **f = NULL;
    double temp, util, used, total, fan, power;

    if (out) {
        char *nl = strchr(out, '\n');
        if (nl)
            *nl = '\0';
        f = g_strsplit(out, ", ", 7);
    }
    if (!f || g_strv_length(f) < 7 || !parse_num(f[0], &temp) || !parse_num(f[1], &util) ||
        !parse_num(f[2], &used) || !parse_num(f[3], &total)) {
        set_text(sys.gpu_name, "Unavailable");
        set_text(sys.gpu.value, "--");
        set_optional(sys.gpu.detail, NULL);
        set_text(sys.vram.value, "--");
        set_optional(sys.vram.detail, NULL);
        set_text(sys.fan.value, "--");
        meter_set(sys.gpu_m, 0, 2, 2);
        meter_set(sys.vram_m, 0, 2, 2);
        g_strfreev(f);
        return;
    }
    char *name = g_strstrip(g_strdup(g_str_has_prefix(f[6], "NVIDIA ") ? f[6] + 7 : f[6]));
    char *t = g_strdup_printf("%.0f°C", temp), *u = g_strdup_printf("%.0f%%", util);
    char *vd = g_strdup_printf("%.1f / %.1f GiB", used / 1024, total / 1024);
    char *vp = g_strdup_printf("%.0f%%", total > 0 ? used * 100 / total : 0);
    char *fp = parse_num(f[4], &fan) ? g_strdup_printf("%.0f%%", fan) : g_strdup("--");
    char *pw = parse_num(f[5], &power) ? g_strdup_printf("%.1f W", power) : g_strdup("--");
    char *fanpow = g_strdup_printf("%s · %s", fp, pw);

    set_text(sys.gpu_name, name);
    set_optional(sys.gpu.detail, t);
    set_class(sys.gpu.detail, "warn", temp >= 80);
    set_text(sys.gpu.value, u);
    meter_set(sys.gpu_m, util / 100, 0.9, 2);
    set_optional(sys.vram.detail, vd);
    set_text(sys.vram.value, vp);
    meter_set(sys.vram_m, total > 0 ? used / total : 0, 0.9, 0.97);
    set_text(sys.fan.value, fanpow);
    g_free(name);
    g_free(t);
    g_free(u);
    g_free(vd);
    g_free(vp);
    g_free(fp);
    g_free(pw);
    g_free(fanpow);
    g_strfreev(f);
}

static void sys_refresh(void)
{
    guint64 total, idle, temp_milli;
    char buf[96], *text = NULL;

    if (read_cpu(&total, &idle)) {
        if (sys.prev_total && total > sys.prev_total) {
            double busy = 1.0 - (double)(idle - sys.prev_idle) / (double)(total - sys.prev_total);
            busy = CLAMP(busy, 0.0, 1.0);
            snprintf(buf, sizeof buf, "%.0f%%", busy * 100);
            set_text(sys.cpu.value, buf);
            meter_set(sys.cpu_m, busy, 0.9, 2);
        }
        sys.prev_total = total;
        sys.prev_idle = idle;
    }
    if (sys.temp_path && read_u64(sys.temp_path, &temp_milli)) {
        snprintf(buf, sizeof buf, "%.0f°C", temp_milli / 1000.0);
        set_optional(sys.cpu.detail, buf);
        set_class(sys.cpu.detail, "warn", temp_milli >= 90000);
    }
    if (read_text("/proc/loadavg", &text)) {
        char **parts = g_strsplit(text, " ", 4);
        if (g_strv_length(parts) >= 3) {
            snprintf(buf, sizeof buf, "%s  %s  %s", parts[0], parts[1], parts[2]);
            set_text(sys.load.value, buf);
        }
        g_strfreev(parts);
        g_free(text);
    }
    if (read_text("/proc/meminfo", &text)) {
        guint64 mem_total = 0, mem_avail = 0;
        for (char *line = text; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL) {
            if (g_str_has_prefix(line, "MemTotal:"))
                mem_total = g_ascii_strtoull(line + 9, NULL, 10);
            else if (g_str_has_prefix(line, "MemAvailable:"))
                mem_avail = g_ascii_strtoull(line + 13, NULL, 10);
        }
        if (mem_total) {
            double used = (double)(mem_total - mem_avail), frac = used / (double)mem_total;
            snprintf(buf, sizeof buf, "%.1f / %.1f GiB", used / 1048576.0, mem_total / 1048576.0);
            set_optional(sys.mem.detail, buf);
            snprintf(buf, sizeof buf, "%.0f%%", frac * 100);
            set_text(sys.mem.value, buf);
            meter_set(sys.mem_m, frac, 0.9, 2);
        }
        g_free(text);
    }
    struct statvfs st;
    if (statvfs("/", &st) == 0 && st.f_blocks) {
        double gib = 1073741824.0, frsize = (double)st.f_frsize;
        double used = (double)(st.f_blocks - st.f_bfree) * frsize, avail = (double)st.f_bavail * frsize;
        double frac = used + avail > 0 ? used / (used + avail) : 0;
        snprintf(buf, sizeof buf, "%.0f / %.0f GiB", used / gib, (double)st.f_blocks * frsize / gib);
        set_optional(sys.disk.detail, buf);
        snprintf(buf, sizeof buf, "%.0f%%", frac * 100);
        set_text(sys.disk.value, buf);
        meter_set(sys.disk_m, frac, 0.85, 0.92);
        snprintf(buf, sizeof buf, "%.0f GiB", avail / gib);
        set_text(sys.disk_free.value, buf);
    }
    if (!sys.gpu_busy) {
        static const char *const argv[] = {
            "nvidia-smi",
            "--query-gpu=temperature.gpu,utilization.gpu,memory.used,memory.total,fan.speed,power.draw,name",
            "--format=csv,noheader,nounits", NULL};
        sys.gpu_busy = TRUE;
        run_argv(argv, 3000, sys_gpu_done, NULL);
    }
}

static void open_fan_control(GtkButton *b, gpointer data)
{
    (void)b;
    (void)data;
    static const char *const argv[] = {"setsid", "-f", "chromium", "--app=" FAN_CONTROL_URL, NULL};
    run_detached(argv);
    popup_quit();
}

static void build_system(GtkWidget *card)
{
    char *model = cpu_model();

    gtk_widget_set_size_request(card, 310, -1);
    sys.chip = heading(card, "System", 24);
    set_text(sys.chip, model);
    g_free(model);
    sys.cpu = row_new(card, "CPU");
    sys.cpu_m = meter_new(card);
    sys.load = row_new(card, "Load");
    sys.mem = row_new(card, "Memory");
    sys.mem_m = meter_new(card);
    sys.disk = row_new(card, "Disk /");
    sys.disk_m = meter_new(card);
    sys.disk_free = row_new(card, "Free");
    divider(card);
    sys.gpu_name = heading(card, "GPU", 26);
    sys.gpu = row_new(card, "Utilization");
    sys.gpu_m = meter_new(card);
    sys.vram = row_new(card, "VRAM");
    sys.vram_m = meter_new(card);
    sys.fan = row_new(card, "Fan · Power");
    divider(card);
    GtkWidget *row = hbox(6);
    add(row, button_new("Fan Control (CoolerControl)", G_CALLBACK(open_fan_control), NULL));
    add(card, row);

    sys.temp_path = cpu_temp_path();
    refresh_fn = sys_refresh;
}

/* ---------- audio ---------- */

typedef struct {
    const char *target, *tag, *list_tag;
    GtkWidget *device, *scale, *pct, *mute, *list;
    char *sig;
    gint64 touched;
    int pending, sent;
    gboolean sending, syncing;
} AudioSide;

static AudioSide aout = {.target = "@DEFAULT_AUDIO_SINK@", .tag = "out", .list_tag = "sink"};
static AudioSide ain = {.target = "@DEFAULT_AUDIO_SOURCE@", .tag = "in", .list_tag = "source"};
static gboolean audio_busy;

static void volume_send(AudioSide *s);

static void volume_sent(char *out, gpointer p)
{
    AudioSide *s = p;
    (void)out;
    s->sending = FALSE;
    if (s->pending != s->sent)
        volume_send(s);
}

/* Sends the latest slider value; drags coalesce while a command is in flight. */
static void volume_send(AudioSide *s)
{
    char pct[16];
    s->sending = TRUE;
    s->sent = s->pending;
    snprintf(pct, sizeof pct, "%d%%", s->sent);
    const char *argv[] = {"wpctl", "set-volume", "-l", "1.0", s->target, pct, NULL};
    run_argv(argv, 3000, volume_sent, s);
}

static void on_volume(GtkRange *range, gpointer p)
{
    AudioSide *s = p;
    char pct[16];
    int v = (int)(gtk_range_get_value(range) + 0.5);

    if (s->syncing)
        return;
    snprintf(pct, sizeof pct, "%d%%", v);
    set_text(s->pct, pct);
    s->touched = g_get_monotonic_time();
    s->pending = v;
    if (!s->sending)
        volume_send(s);
}

static void on_mute(GObject *sw, GParamSpec *ps, gpointer p)
{
    AudioSide *s = p;
    (void)ps;
    if (s->syncing)
        return;
    s->touched = g_get_monotonic_time();
    const char *argv[] = {"wpctl", "set-mute", s->target, gtk_switch_get_active(GTK_SWITCH(sw)) ? "1" : "0", NULL};
    run_argv(argv, 3000, after_action, NULL);
}

static void on_pick_device(GtkButton *b, gpointer p)
{
    (void)p;
    const char *argv[] = {"wpctl", "set-default", g_object_get_data(G_OBJECT(b), "id"), NULL};
    run_argv(argv, 3000, after_action, NULL);
}

static void side_build(GtkWidget *card, AudioSide *s, const char *title, const char *mute, const char *list)
{
    GtkWidget *row = hbox(8);

    s->device = heading(card, title, 26);
    s->scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 100, 1);
    gtk_scale_set_draw_value(GTK_SCALE(s->scale), FALSE);
    gtk_widget_set_hexpand(s->scale, TRUE);
    s->pct = label_new("--", NULL);
    gtk_label_set_xalign(GTK_LABEL(s->pct), 1);
    gtk_label_set_width_chars(GTK_LABEL(s->pct), 4);
    add(row, s->scale);
    add(row, s->pct);
    add(card, row);
    s->mute = switch_row(card, mute);
    add(card, label_new(list, "key"));
    s->list = vbox(0);
    add(card, s->list);
    g_signal_connect(s->scale, "value-changed", G_CALLBACK(on_volume), s);
    g_signal_connect(s->mute, "notify::active", G_CALLBACK(on_mute), s);
}

static void side_apply(AudioSide *s, int vol, gboolean muted, const char *desc)
{
    char pct[16];

    set_text(s->device, desc);
    gtk_widget_set_sensitive(s->scale, TRUE);
    gtk_widget_set_sensitive(s->mute, TRUE);
    if (g_get_monotonic_time() - s->touched < 1200 * G_TIME_SPAN_MILLISECOND)
        return; /* the user is adjusting it; don't fight the slider */
    s->syncing = TRUE;
    gtk_range_set_value(GTK_RANGE(s->scale), vol);
    gtk_switch_set_active(GTK_SWITCH(s->mute), muted);
    s->syncing = FALSE;
    snprintf(pct, sizeof pct, "%d%%", vol);
    set_text(s->pct, pct);
}

static void side_missing(AudioSide *s, const char *what)
{
    set_text(s->device, what);
    set_text(s->pct, "--");
    gtk_widget_set_sensitive(s->scale, FALSE);
    gtk_widget_set_sensitive(s->mute, FALSE);
}

/* sig holds "id\tdefault\tdescription" lines. */
static void side_list(AudioSide *s, const char *sig)
{
    if (!g_strcmp0(s->sig, sig))
        return;
    g_free(s->sig);
    s->sig = g_strdup(sig);
    clear_box(s->list);
    char **lines = g_strsplit(sig, "\n", -1);
    for (char **l = lines; *l; l++) {
        char **f = g_strsplit(*l, "\t", 3);
        if (g_strv_length(f) == 3) {
            GtkWidget *b = choice_new(f[2], !strcmp(f[1], "1"));
            g_object_set_data_full(G_OBJECT(b), "id", g_strdup(f[0]), g_free);
            g_signal_connect(b, "clicked", G_CALLBACK(on_pick_device), NULL);
            add(s->list, b);
        }
        g_strfreev(f);
    }
    g_strfreev(lines);
    if (!gtk_widget_get_first_child(s->list))
        add(s->list, label_new("None", "dim"));
}

static void audio_done(char *out, gpointer data)
{
    (void)data;
    gboolean have_out = FALSE, have_in = FALSE;
    GString *sinks = g_string_new(NULL), *sources = g_string_new(NULL);
    char **lines = g_strsplit(out ? out : "", "\n", -1);

    audio_busy = FALSE;
    for (char **l = lines; *l; l++) {
        char **f = g_strsplit(*l, "\t", 4);
        if (g_strv_length(f) == 4) {
            AudioSide *side = !strcmp(f[0], aout.tag) ? &aout : !strcmp(f[0], ain.tag) ? &ain : NULL;
            if (side) {
                side_apply(side, atoi(f[1]), !strcmp(f[2], "1"), f[3]);
                *(side == &aout ? &have_out : &have_in) = TRUE;
            } else if (!strcmp(f[0], aout.list_tag) || !strcmp(f[0], ain.list_tag)) {
                g_string_append_printf(!strcmp(f[0], aout.list_tag) ? sinks : sources, "%s\t%s\t%s\n", f[1], f[2], f[3]);
            }
        }
        g_strfreev(f);
    }
    g_strfreev(lines);
    if (!have_out)
        side_missing(&aout, out ? "No output device" : "Audio unavailable");
    if (!have_in)
        side_missing(&ain, out ? "No input device" : "Audio unavailable");
    side_list(&aout, sinks->str);
    side_list(&ain, sources->str);
    g_string_free(sinks, TRUE);
    g_string_free(sources, TRUE);
}

static void audio_refresh(void)
{
    if (audio_busy)
        return;
    audio_busy = TRUE;
    const char *argv[] = {audio_helper, "--popup", NULL};
    run_c(argv, 4000, audio_done, NULL);
}

static void build_audio(GtkWidget *card)
{
    gtk_widget_set_size_request(card, 310, -1);
    side_build(card, &aout, "Output", "Mute Output", "Output Devices");
    divider(card);
    side_build(card, &ain, "Microphone", "Mute Microphone", "Input Devices");
    refresh_fn = audio_refresh;
}

/* ---------- network ---------- */

/* How a network has to be joined, from nmcli's SECURITY column (e.g. "WPA2 WPA3", "OWE", "802.1X", "--"). */
typedef enum { SEC_OPEN, SEC_OWE, SEC_WEP, SEC_PSK, SEC_SAE, SEC_UNSUPPORTED } SecKind;

typedef struct {
    char *id;   /* lowercase hex of the raw SSID bytes: a network's identity, valid for any SSID */
    char *name; /* printable label only */
    char *security, *uuid; /* uuid: the saved NetworkManager profile for this SSID, if any */
    int signal;
    gboolean in_use;
} Wifi;

typedef struct {
    char *uuid;
    guint64 used; /* profile timestamp: the most recently used profile wins when several share an SSID */
} Saved;

#define SAVED_WINDOW 16 /* GetSettings calls in flight at once */

typedef struct {
    GVariant *paths; /* the ao array from ListConnections */
    guint next, count;
    int in_flight;
    gboolean ok;
    GHashTable *found; /* SSID hex -> Saved */
} SavedQuery;

typedef struct {
    char *id, *name, *conn_path, *active_path;
    guint8 *ssid;
    gsize ssid_len;
    SecKind kind;
    GVariant *psk; /* the password; its buffer is zeroed when the last reference (ours or GDBus's) drops */
    gint64 deadline;
    guint timer;
    gboolean polling, with_password;
} Join;

static struct {
    GtkWidget *state, *wifi_box, *radio, *networks_label, *list, *pw_box, *pw_label, *pw_entry, *pw_join, *pw_error;
    Row conn, iface, ip, rate;
    char *dev_out, *radio_out, *list_out;
    GDBusConnection *bus;
    GHashTable *saved; /* SSID hex -> Saved */
    Join *join;
    int pending;
    char *rate_iface, *wifi_iface, *sig, *busy_id, *pw_id, *pw_name;
    SecKind pw_kind;
    guint64 rx, tx;
    gint64 rate_t;
    gboolean syncing, bus_ready;
} net;

static char *iface_ipv4(const char *iface)
{
    struct ifaddrs *ifs = NULL;
    char *res = NULL;

    if (!iface || getifaddrs(&ifs) != 0)
        return NULL;
    for (struct ifaddrs *i = ifs; i && !res; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || strcmp(i->ifa_name, iface))
            continue;
        char addr[INET_ADDRSTRLEN];
        const struct sockaddr_in *sin = (const void *)i->ifa_addr, *mask = (const void *)i->ifa_netmask;
        inet_ntop(AF_INET, &sin->sin_addr, addr, sizeof addr);
        res = g_strdup_printf("%s/%d", addr, mask ? __builtin_popcount(mask->sin_addr.s_addr) : 32);
    }
    freeifaddrs(ifs);
    return res;
}

static void net_rate(const char *iface)
{
    guint64 rx, tx;
    gint64 now = g_get_monotonic_time();

    if (!iface) {
        set_text(net.rate.value, "--");
        return;
    }
    char *rxp = g_strdup_printf("/sys/class/net/%s/statistics/rx_bytes", iface);
    char *txp = g_strdup_printf("/sys/class/net/%s/statistics/tx_bytes", iface);
    if (read_u64(rxp, &rx) && read_u64(txp, &tx)) {
        if (!g_strcmp0(net.rate_iface, iface) && now > net.rate_t && rx >= net.rx && tx >= net.tx) {
            double secs = (double)(now - net.rate_t) / G_TIME_SPAN_SECOND;
            char *down = fmt_rate((double)(rx - net.rx) / secs), *up = fmt_rate((double)(tx - net.tx) / secs);
            char *text = g_strdup_printf("↓ %s  ↑ %s", down, up);
            set_text(net.rate.value, text);
            g_free(text);
            g_free(down);
            g_free(up);
        }
        g_free(net.rate_iface);
        net.rate_iface = g_strdup(iface);
        net.rx = rx;
        net.tx = tx;
        net.rate_t = now;
    }
    g_free(rxp);
    g_free(txp);
}

static int wifi_bars(int signal)
{
    return signal >= 75 ? 4 : signal >= 50 ? 3 : signal >= 25 ? 2 : 1;
}

static GtkWidget *bars_new(int bars)
{
    static const char *const glyphs[] = {"▂", "▄", "▆", "█"};
    GString *m = g_string_new("<span foreground='#f2f2f2'>");
    GtkWidget *l = gtk_label_new(NULL);

    for (int i = 0; i < 4; i++) {
        if (i == bars)
            g_string_append(m, "</span><span foreground='#2c2c2c'>");
        g_string_append(m, glyphs[i]);
    }
    g_string_append(m, "</span>");
    gtk_label_set_markup(GTK_LABEL(l), m->str);
    g_string_free(m, TRUE);
    return l;
}

#define NM_BUS "org.freedesktop.NetworkManager"
#define NM_PATH "/org/freedesktop/NetworkManager"
#define NM_SETTINGS_PATH NM_PATH "/Settings"
#define NM_CONN_IFACE NM_BUS ".Settings.Connection"
#define NM_ACTIVE_IFACE NM_BUS ".Connection.Active"

static void net_step(void);

static SecKind sec_kind(const char *security)
{
    char **words = g_strsplit(security ? security : "", " ", -1);
    gboolean psk = FALSE, sae = FALSE, wep = FALSE, owe = FALSE, other = FALSE;

    for (char **w = words; *w; w++) {
        if (!**w || !strcmp(*w, "--"))
            continue;
        if (!strcmp(*w, "WPA") || !strcmp(*w, "WPA1") || !strcmp(*w, "WPA2"))
            psk = TRUE;
        else if (!strcmp(*w, "WPA3"))
            sae = TRUE;
        else if (!strcmp(*w, "WEP"))
            wep = TRUE;
        else if (!strcmp(*w, "OWE") || !strcmp(*w, "OWE-TM"))
            owe = TRUE;
        else
            other = TRUE; /* 802.1X and anything this popup does not know how to join */
    }
    g_strfreev(words);
    return other ? SEC_UNSUPPORTED : psk ? SEC_PSK : sae ? SEC_SAE : wep ? SEC_WEP : owe ? SEC_OWE : SEC_OPEN;
}

static gboolean sec_needs_password(SecKind kind)
{
    return kind == SEC_PSK || kind == SEC_SAE || kind == SEC_WEP;
}

static guint8 *hex_decode(const char *hex, gsize *len)
{
    gsize n = strlen(hex);
    guint8 *out;

    if (n == 0 || n % 2 || n > 64) /* an SSID is 1-32 bytes */
        return NULL;
    out = g_malloc(n / 2);
    for (gsize i = 0; i < n / 2; i++) {
        int hi = g_ascii_xdigit_value(hex[2 * i]), lo = g_ascii_xdigit_value(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) {
            g_free(out);
            return NULL;
        }
        out[i] = (guint8)(hi << 4 | lo);
    }
    *len = n / 2;
    return out;
}

static char *hex_encode(const guint8 *bytes, gsize n)
{
    GString *s = g_string_sized_new(n * 2);

    for (gsize i = 0; i < n; i++)
        g_string_append_printf(s, "%02x", bytes[i]);
    return g_string_free(s, FALSE);
}

/* Status line above the network list: "Networks", or a warning when the last join is up but was not saved. */
static void net_save_note(gboolean saved)
{
    set_text(net.networks_label, saved ? "Networks" : "Connected (not saved)");
    set_class(net.networks_label, "warn", !saved);
}

static void net_connect_finish(gboolean ok, gboolean with_password)
{
    net_save_note(TRUE);
    g_clear_pointer(&net.busy_id, g_free);
    if (with_password) {
        gtk_widget_set_sensitive(net.pw_box, TRUE);
        if (ok) {
            g_clear_pointer(&net.pw_id, g_free);
            g_clear_pointer(&net.pw_name, g_free);
            gtk_widget_set_visible(net.pw_box, FALSE);
        } else {
            set_optional(net.pw_error, "Could not join. Check the password.");
            gtk_widget_grab_focus(net.pw_entry);
        }
    }
    g_clear_pointer(&net.sig, g_free); /* rebuild the list without the busy marker */
    refresh();
}

static void net_connect_done(char *out, gpointer data)
{
    net_connect_finish(out != NULL, GPOINTER_TO_INT(data));
}

static void net_busy(const char *id)
{
    g_free(net.busy_id);
    net.busy_id = g_strdup(id);
    g_clear_pointer(&net.sig, g_free);
}

/* Activates a saved profile by UUID, whatever it is called. */
static void net_activate(const char *id, const char *uuid)
{
    const char *argv[] = {"nmcli", "--wait", "20", "connection", "up", "uuid", uuid,
                          net.wifi_iface ? "ifname" : NULL, net.wifi_iface, NULL};

    net_busy(id);
    run_c(argv, 25000, net_connect_done, GINT_TO_POINTER(FALSE));
    refresh();
}

/* ---- joining an unsaved network over NetworkManager's D-Bus API, so a password never appears in argv ---- */

/* Destroy notify for the password's GVariant: GLib calls it only once the last reference is gone, including the
 * one GDBus holds while the message is still being sent, so the buffer is never touched while in use. */
static void secret_free(gpointer p)
{
    explicit_bzero(p, strlen(p));
    g_free(p);
}

static void join_wipe(Join *j)
{
    g_clear_pointer(&j->psk, g_variant_unref);
}

static void join_free(Join *j)
{
    if (j->timer)
        g_source_remove(j->timer);
    join_wipe(j);
    if (net.join == j)
        net.join = NULL;
    g_free(j->id);
    g_free(j->name);
    g_free(j->ssid);
    g_free(j->conn_path);
    g_free(j->active_path);
    g_free(j);
}

/* Update2 (to-disk) came back: the connection is up either way, so a failed save only changes the status line. */
static void join_saved(GObject *src, GAsyncResult *res, gpointer p)
{
    Join *j = p;
    GError *err = NULL;
    GVariant *r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &err);
    gboolean with_password = j->with_password;
    gboolean cancelled = !r && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED);

    g_clear_error(&err);
    if (r)
        g_variant_unref(r);
    join_free(j);
    if (cancelled)
        return;
    net_connect_finish(TRUE, with_password);
    if (!r)
        net_save_note(FALSE); /* still connected, and the working connection is left alone */
}

/* ok: the connection is up, so ask NetworkManager to keep the profile (it was created volatile) and report once
 * that is answered. Otherwise drop the half-made profile. */
static void join_settle(Join *j, gboolean ok)
{
    gboolean with_password = j->with_password;

    if (ok && j->conn_path) {
        if (j->timer) {
            g_source_remove(j->timer);
            j->timer = 0;
        }
        g_dbus_connection_call(net.bus, NM_BUS, j->conn_path, NM_CONN_IFACE, "Update2",
                               g_variant_new("(a{sa{sv}}ua{sv})", NULL, (guint32)1 /* to-disk */, NULL),
                               G_VARIANT_TYPE("(a{sv})"), G_DBUS_CALL_FLAGS_NONE, 5000, app_cancel, join_saved, j);
        return;
    }
    if (j->conn_path)
        g_dbus_connection_call(net.bus, NM_BUS, j->conn_path, NM_CONN_IFACE, "Delete", NULL, NULL,
                               G_DBUS_CALL_FLAGS_NONE, 3000, NULL, NULL, NULL);
    join_free(j);
    net_connect_finish(ok, with_password);
}

static void join_error(Join *j, GError *err)
{
    gboolean cancelled = g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED);

    g_error_free(err);
    join_wipe(j);
    if (cancelled)
        join_free(j);
    else
        join_settle(j, FALSE);
}

static const char *join_key_mgmt(SecKind kind)
{
    return kind == SEC_OWE ? "owe" : kind == SEC_SAE ? "sae" : kind == SEC_WEP ? "none" : "wpa-psk";
}

static GVariant *join_settings(const Join *j)
{
    GVariantBuilder top, conn, wifi, sec;

    g_variant_builder_init(&conn, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&conn, "{sv}", "id", g_variant_new_string(j->name));
    g_variant_builder_add(&conn, "{sv}", "type", g_variant_new_string("802-11-wireless"));
    g_variant_builder_init(&wifi, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&wifi, "{sv}", "ssid",
                          g_variant_new_fixed_array(G_VARIANT_TYPE_BYTE, j->ssid, j->ssid_len, 1));
    if (j->kind != SEC_OPEN)
        g_variant_builder_add(&wifi, "{sv}", "security", g_variant_new_string("802-11-wireless-security"));
    g_variant_builder_init(&top, G_VARIANT_TYPE("a{sa{sv}}"));
    g_variant_builder_add(&top, "{sa{sv}}", "connection", &conn);
    g_variant_builder_add(&top, "{sa{sv}}", "802-11-wireless", &wifi);
    if (j->kind != SEC_OPEN) {
        g_variant_builder_init(&sec, G_VARIANT_TYPE_VARDICT);
        g_variant_builder_add(&sec, "{sv}", "key-mgmt", g_variant_new_string(join_key_mgmt(j->kind)));
        if (j->psk)
            g_variant_builder_add(&sec, "{sv}", j->kind == SEC_WEP ? "wep-key0" : "psk", j->psk);
        g_variant_builder_add(&top, "{sa{sv}}", "802-11-wireless-security", &sec);
    }
    return g_variant_builder_end(&top);
}

/* Polls the new active connection until it is up (or gone / out of time). */
static void join_state(GObject *src, GAsyncResult *res, gpointer p)
{
    Join *j = p;
    GError *err = NULL;
    GVariant *r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &err), *v = NULL;
    guint32 state = 0;

    j->polling = FALSE;
    if (!r) {
        gboolean cancelled = g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED);
        g_error_free(err); /* any other error: the active connection is gone, so activation failed */
        if (cancelled)
            join_free(j);
        else
            join_settle(j, FALSE);
        return;
    }
    g_variant_get(r, "(v)", &v);
    if (g_variant_is_of_type(v, G_VARIANT_TYPE_UINT32))
        state = g_variant_get_uint32(v);
    g_variant_unref(v);
    g_variant_unref(r);
    if (state == 2) /* NM_ACTIVE_CONNECTION_STATE_ACTIVATED */
        join_settle(j, TRUE);
    else if (state == 4 || g_get_monotonic_time() > j->deadline) /* ...DEACTIVATED, or too slow */
        join_settle(j, FALSE);
}

static gboolean join_poll(gpointer p)
{
    Join *j = p;

    if (!j->polling) {
        j->polling = TRUE;
        g_dbus_connection_call(net.bus, NM_BUS, j->active_path, "org.freedesktop.DBus.Properties", "Get",
                               g_variant_new("(ss)", NM_ACTIVE_IFACE, "State"), G_VARIANT_TYPE("(v)"),
                               G_DBUS_CALL_FLAGS_NONE, 5000, app_cancel, join_state, j);
    }
    return G_SOURCE_CONTINUE;
}

static void join_added(GObject *src, GAsyncResult *res, gpointer p)
{
    Join *j = p;
    GError *err = NULL;
    GVariant *r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &err);
    const char *conn = NULL, *active = NULL;

    if (!r) {
        join_error(j, err);
        return;
    }
    join_wipe(j); /* NetworkManager has the password now */
    g_variant_get_child(r, 0, "&o", &conn);
    g_variant_get_child(r, 1, "&o", &active);
    j->conn_path = g_strdup(conn);
    j->active_path = g_strdup(active);
    g_variant_unref(r);
    j->deadline = g_get_monotonic_time() + 25 * G_TIME_SPAN_SECOND;
    j->timer = g_timeout_add(500, join_poll, j);
}

static void join_device(GObject *src, GAsyncResult *res, gpointer p)
{
    Join *j = p;
    GError *err = NULL;
    GVariant *r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &err);
    const char *device;
    GVariantBuilder options;

    if (!r) {
        join_error(j, err);
        return;
    }
    g_variant_get(r, "(&o)", &device);
    /* "volatile": the profile is neither saved nor kept once it is deactivated, so a popup that closes mid-join,
     * or a wrong password, can never leave a broken profile behind. join_settle() saves it once it is up. */
    g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&options, "{sv}", "persist", g_variant_new_string("volatile"));
    g_dbus_connection_call(net.bus, NM_BUS, NM_PATH, NM_BUS, "AddAndActivateConnection2",
                           g_variant_new("(@a{sa{sv}}ooa{sv})", join_settings(j), device, "/", &options),
                           G_VARIANT_TYPE("(ooa{sv})"), G_DBUS_CALL_FLAGS_NONE, 20000, app_cancel, join_added, j);
    g_variant_unref(r);
}

/* password (owned) is NULL for open and OWE networks. It is zeroed once NetworkManager has it. */
static void net_join(const char *id, const char *name, SecKind kind, char *password)
{
    gboolean with_password = password != NULL;
    guint8 *ssid = NULL;
    gsize ssid_len = 0;
    Join *j;

    if (!net.join && net.bus && net.wifi_iface && kind != SEC_UNSUPPORTED && sec_needs_password(kind) == with_password)
        ssid = hex_decode(id, &ssid_len);
    if (!ssid) {
        if (!net.join) /* a join already in flight keeps its own busy state */
            net_connect_finish(FALSE, with_password);
        if (password) {
            explicit_bzero(password, strlen(password));
            g_free(password);
        }
        return;
    }
    j = g_new0(Join, 1);
    j->id = g_strdup(id);
    j->name = g_strdup(name && *name ? name : id);
    j->ssid = ssid;
    j->ssid_len = ssid_len;
    j->kind = kind;
    j->with_password = with_password;
    if (password) /* the GVariant owns the buffer from here and zeroes it when its last reference drops */
        j->psk = g_variant_ref_sink(
            g_variant_new_from_data(G_VARIANT_TYPE_STRING, password, strlen(password) + 1, TRUE, secret_free, password));
    net.join = j;
    net_busy(id);
    g_dbus_connection_call(net.bus, NM_BUS, NM_PATH, NM_BUS, "GetDeviceByIpIface",
                           g_variant_new("(s)", net.wifi_iface), G_VARIANT_TYPE("(o)"), G_DBUS_CALL_FLAGS_NONE, 5000,
                           app_cancel, join_device, j);
    refresh();
}

/* Clears the password field and drops any password still held by a join that has not been sent. */
static void net_shutdown(void)
{
    if (net.pw_entry)
        gtk_editable_set_text(GTK_EDITABLE(net.pw_entry), "");
    if (net.join) {
        join_wipe(net.join);
        if (net.join->timer) {
            g_source_remove(net.join->timer);
            net.join->timer = 0;
        }
    }
}

static void on_wifi_row(GtkButton *b, gpointer p)
{
    (void)p;
    const char *id = g_object_get_data(G_OBJECT(b), "id");
    const char *name = g_object_get_data(G_OBJECT(b), "name");
    const char *uuid = g_object_get_data(G_OBJECT(b), "uuid");
    SecKind kind = sec_kind(g_object_get_data(G_OBJECT(b), "security"));
    gboolean in_use = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "in-use"));

    if (in_use && net.wifi_iface) {
        const char *argv[] = {"nmcli", "device", "disconnect", net.wifi_iface, NULL};
        run_c(argv, 10000, after_action, NULL);
    } else if (uuid) {
        net_activate(id, uuid);
    } else if (kind == SEC_UNSUPPORTED) {
        return; /* the button is disabled; enterprise networks are set up in the system network settings */
    } else if (sec_needs_password(kind)) {
        char *text = g_strdup_printf("Password for %s", name);
        g_free(net.pw_id);
        net.pw_id = g_strdup(id);
        g_free(net.pw_name);
        net.pw_name = g_strdup(name);
        net.pw_kind = kind;
        set_text(net.pw_label, text);
        g_free(text);
        gtk_editable_set_text(GTK_EDITABLE(net.pw_entry), "");
        set_optional(net.pw_error, NULL);
        gtk_widget_set_visible(net.pw_box, TRUE);
        gtk_widget_grab_focus(net.pw_entry);
    } else {
        net_join(id, name, kind, NULL); /* open, or Enhanced Open (OWE): no password to ask for */
    }
}

static void on_pw_join(GtkWidget *w, gpointer p)
{
    (void)w;
    (void)p;
    const char *text = gtk_editable_get_text(GTK_EDITABLE(net.pw_entry));
    char *pw;

    if (!net.pw_id || !*text || net.join)
        return;
    pw = g_strdup(text);
    gtk_editable_set_text(GTK_EDITABLE(net.pw_entry), ""); /* the field never keeps the password once submitted */
    set_optional(net.pw_error, NULL);
    gtk_widget_set_sensitive(net.pw_box, FALSE);
    net_join(net.pw_id, net.pw_name, net.pw_kind, pw);
}

static void on_pw_cancel(GtkButton *b, gpointer p)
{
    (void)b;
    (void)p;
    g_clear_pointer(&net.pw_id, g_free);
    g_clear_pointer(&net.pw_name, g_free);
    gtk_editable_set_text(GTK_EDITABLE(net.pw_entry), "");
    gtk_widget_set_visible(net.pw_box, FALSE);
}

static void on_radio(GObject *sw, GParamSpec *ps, gpointer p)
{
    (void)ps;
    (void)p;
    if (net.syncing)
        return;
    const char *argv[] = {"nmcli", "radio", "wifi", gtk_switch_get_active(GTK_SWITCH(sw)) ? "on" : "off", NULL};
    run_c(argv, 8000, after_action, NULL);
}

/* ---- saved profiles: NetworkManager's own list, matched by the stored SSID bytes rather than the profile name ---- */

static void saved_free(gpointer p)
{
    Saved *s = p;
    g_free(s->uuid);
    g_free(s);
}

static void saved_done(SavedQuery *q)
{
    if (q->ok) {
        if (net.saved)
            g_hash_table_destroy(net.saved);
        net.saved = q->found;
    } else {
        g_hash_table_destroy(q->found);
    }
    g_clear_pointer(&q->paths, g_variant_unref);
    g_free(q);
    net_step();
}

static void saved_settings(GObject *src, GAsyncResult *res, gpointer p);

/* Keeps up to SAVED_WINDOW GetSettings calls in flight until every profile has been read. */
static void saved_pump(SavedQuery *q)
{
    while (q->in_flight < SAVED_WINDOW && q->next < q->count) {
        const char *path = NULL;
        g_variant_get_child(q->paths, q->next++, "&o", &path);
        q->in_flight++;
        g_dbus_connection_call(net.bus, NM_BUS, path, NM_CONN_IFACE, "GetSettings", NULL,
                               G_VARIANT_TYPE("(a{sa{sv}})"), G_DBUS_CALL_FLAGS_NONE, 3000, app_cancel,
                               saved_settings, q);
    }
    if (!q->in_flight && q->next >= q->count)
        saved_done(q);
}

static void saved_settings(GObject *src, GAsyncResult *res, gpointer p)
{
    SavedQuery *q = p;
    GVariant *r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, NULL);

    q->in_flight--;
    if (r) {
        GVariant *settings = g_variant_get_child_value(r, 0);
        GVariant *conn = g_variant_lookup_value(settings, "connection", G_VARIANT_TYPE_VARDICT);
        GVariant *wifi = g_variant_lookup_value(settings, "802-11-wireless", G_VARIANT_TYPE_VARDICT);
        GVariant *ssid = wifi ? g_variant_lookup_value(wifi, "ssid", G_VARIANT_TYPE_BYTESTRING) : NULL;
        const char *uuid = NULL;
        guint64 used = 0;

        if (conn) {
            g_variant_lookup(conn, "uuid", "&s", &uuid);
            g_variant_lookup(conn, "timestamp", "t", &used);
        }
        if (ssid && uuid) {
            gsize n;
            const guint8 *bytes = g_variant_get_fixed_array(ssid, &n, 1);
            char *key = n ? hex_encode(bytes, n) : NULL;
            const Saved *old = key ? g_hash_table_lookup(q->found, key) : NULL;

            if (key && (!old || used > old->used)) {
                Saved *s = g_new0(Saved, 1);
                s->uuid = g_strdup(uuid);
                s->used = used;
                g_hash_table_replace(q->found, key, s);
            } else {
                g_free(key);
            }
        }
        g_clear_pointer(&ssid, g_variant_unref);
        g_clear_pointer(&wifi, g_variant_unref);
        g_clear_pointer(&conn, g_variant_unref);
        g_variant_unref(settings);
        g_variant_unref(r);
    }
    saved_pump(q);
}

static void saved_list(GObject *src, GAsyncResult *res, gpointer p)
{
    SavedQuery *q = g_new0(SavedQuery, 1);
    GVariant *r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, NULL);

    (void)p;
    q->found = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, saved_free);
    q->ok = r != NULL;
    if (r) {
        q->paths = g_variant_get_child_value(r, 0);
        q->count = (guint)g_variant_n_children(q->paths);
        g_variant_unref(r);
    }
    saved_pump(q);
}

static void wifi_free(gpointer p)
{
    Wifi *w = p;
    g_free(w->id);
    g_free(w->name);
    g_free(w->security);
    g_free(w->uuid);
    g_free(w);
}

static int wifi_cmp(gconstpointer a, gconstpointer b)
{
    const Wifi *x = *(Wifi *const *)a, *y = *(Wifi *const *)b;
    if (x->in_use != y->in_use)
        return y->in_use - x->in_use;
    return y->signal - x->signal;
}

/* Lines are IN-USE:SIGNAL:SECURITY:SSID-HEX:SSID; the hex field is the identity, the SSID only a label. */
static void net_list(gboolean enabled)
{
    GHashTable *by_id = g_hash_table_new(g_str_hash, g_str_equal);
    GPtrArray *nets = g_ptr_array_new_with_free_func(wifi_free);
    GString *sig = g_string_new(enabled ? "on\n" : "off\n");
    char **lines = g_strsplit(enabled && net.list_out ? net.list_out : "", "\n", -1);

    for (char **l = lines; *l; l++) {
        GPtrArray *f = nm_fields(*l);
        char *id = f->len >= 5 ? g_ascii_strdown(g_ptr_array_index(f, 3), -1) : g_strdup("");
        if (*id) {
            Wifi *w = g_hash_table_lookup(by_id, id);
            if (!w) {
                const Saved *saved = net.saved ? g_hash_table_lookup(net.saved, id) : NULL;
                char *label = g_utf8_make_valid(g_ptr_array_index(f, 4), -1);
                w = g_new0(Wifi, 1);
                w->id = id;
                id = NULL;
                w->name = *label ? label : g_strdup(w->id);
                if (*label)
                    label = NULL;
                g_free(label);
                w->uuid = saved ? g_strdup(saved->uuid) : NULL;
                g_ptr_array_add(nets, w);
                g_hash_table_insert(by_id, w->id, w);
            }
            w->signal = MAX(w->signal, atoi(g_ptr_array_index(f, 1)));
            w->in_use |= !strcmp(g_ptr_array_index(f, 0), "*");
            const char *security = g_ptr_array_index(f, 2);
            if (*security && strcmp(security, "--") != 0 && !w->security)
                w->security = g_strdup(security);
        }
        g_free(id);
        g_ptr_array_free(f, TRUE);
    }
    g_strfreev(lines);
    g_ptr_array_sort(nets, wifi_cmp);
    if (nets->len > 8)
        g_ptr_array_set_size(nets, 8);

    for (guint i = 0; i < nets->len; i++) {
        Wifi *w = g_ptr_array_index(nets, i);
        g_string_append_printf(sig, "%s\x1f%s\x1f%d%d%d\x1f%s\x1f%s\n", w->id, w->name, wifi_bars(w->signal),
                               w->in_use, !g_strcmp0(net.busy_id, w->id), w->uuid ? w->uuid : "",
                               w->security ? w->security : "");
    }
    if (g_strcmp0(net.sig, sig->str)) {
        g_free(net.sig);
        net.sig = g_string_free(sig, FALSE);
        sig = NULL;
        clear_box(net.list);
        for (guint i = 0; i < nets->len; i++) {
            Wifi *w = g_ptr_array_index(nets, i);
            gboolean busy = !g_strcmp0(net.busy_id, w->id);
            SecKind kind = sec_kind(w->security);
            gboolean unsupported = !w->uuid && !w->in_use && kind == SEC_UNSUPPORTED;
            GtkWidget *row = hbox(8), *name = label_new(w->name, NULL);
            GtkWidget *b = gtk_button_new_with_label(busy ? "…" : w->in_use ? "Disconnect" : unsupported ? "Unsupported" : "Connect");

            ellipsize(name, 18);
            gtk_widget_set_hexpand(name, TRUE);
            gtk_widget_add_css_class(b, "btn");
            gtk_widget_set_sensitive(b, !busy && !unsupported);
            if (unsupported)
                gtk_widget_set_tooltip_text(b, "Enterprise or unrecognised security: set this network up in your system network settings");
            g_object_set_data_full(G_OBJECT(b), "id", g_strdup(w->id), g_free);
            g_object_set_data_full(G_OBJECT(b), "name", g_strdup(w->name), g_free);
            g_object_set_data_full(G_OBJECT(b), "uuid", g_strdup(w->uuid), g_free);
            g_object_set_data_full(G_OBJECT(b), "security", g_strdup(w->security), g_free);
            g_object_set_data(G_OBJECT(b), "in-use", GINT_TO_POINTER(w->in_use));
            g_signal_connect(b, "clicked", G_CALLBACK(on_wifi_row), NULL);
            add(row, bars_new(wifi_bars(w->signal)));
            add(row, name);
            add(row, label_new(kind == SEC_OPEN ? "" : "", "key"));
            add(row, b);
            add(net.list, row);
        }
        if (enabled && !nets->len)
            add(net.list, label_new("No networks found", "dim"));
    }
    gtk_widget_set_visible(net.networks_label, enabled);
    gtk_widget_set_visible(net.list, enabled);
    if (sig)
        g_string_free(sig, TRUE);
    g_ptr_array_free(nets, TRUE);
    g_hash_table_destroy(by_id);
}

static void net_render(void)
{
    char *active = NULL, *active_type = NULL, *active_conn = NULL;
    char **lines = g_strsplit(net.dev_out ? net.dev_out : "", "\n", -1);

    g_clear_pointer(&net.wifi_iface, g_free);
    for (char **l = lines; *l; l++) {
        GPtrArray *f = nm_fields(*l);
        if (f->len >= 4) {
            const char *dev = g_ptr_array_index(f, 0), *type = g_ptr_array_index(f, 1);
            const char *state = g_ptr_array_index(f, 2), *conn = g_ptr_array_index(f, 3);
            if (!net.wifi_iface && !strcmp(type, "wifi"))
                net.wifi_iface = g_strdup(dev);
            if (!active && !strcmp(state, "connected") && (!strcmp(type, "ethernet") || !strcmp(type, "wifi"))) {
                active = g_strdup(dev);
                active_type = g_strdup(type);
                active_conn = g_strdup(conn);
            }
        }
        g_ptr_array_free(f, TRUE);
    }
    g_strfreev(lines);

    char *ip = iface_ipv4(active);
    set_text(net.state, active ? "Connected" : net.dev_out ? "Offline" : "Unavailable");
    set_class(net.state, "ok", active != NULL);
    set_class(net.state, "bad", active == NULL);
    set_text(net.conn.key, !active_type ? "Connection" : !strcmp(active_type, "wifi") ? "Wi-Fi" : "Ethernet");
    set_text(net.conn.value, active_conn ? active_conn : "--");
    set_text(net.iface.value, active ? active : "--");
    set_text(net.ip.value, ip ? ip : "--");
    net_rate(active);

    gtk_widget_set_visible(net.wifi_box, net.wifi_iface != NULL);
    gboolean enabled = net.radio_out && g_str_has_prefix(net.radio_out, "enabled");
    net.syncing = TRUE;
    gtk_switch_set_active(GTK_SWITCH(net.radio), enabled);
    net.syncing = FALSE;
    net_list(enabled);
    g_free(ip);
    g_free(active);
    g_free(active_type);
    g_free(active_conn);
}

static void net_step(void)
{
    if (--net.pending == 0)
        net_render();
}

static void net_collect(char *out, gpointer slot)
{
    char **dst = slot;
    g_free(*dst);
    *dst = g_strdup(out);
    net_step();
}

static void net_refresh(void)
{
    static const char *const dev[] = {"nmcli", "-t", "-f", "DEVICE,TYPE,STATE,CONNECTION", "device", NULL};
    static const char *const radio[] = {"nmcli", "-t", "-f", "WIFI", "radio", NULL};
    static const char *const list[] = {"nmcli", "-t", "-f", "IN-USE,SIGNAL,SECURITY,SSID-HEX,SSID", "device", "wifi",
                                       "list", "--rescan", "no", NULL};

    if (net.pending || !net.bus_ready)
        return;
    net.pending = net.bus ? 4 : 3;
    run_c(dev, 5000, net_collect, &net.dev_out);
    run_c(radio, 5000, net_collect, &net.radio_out);
    run_c(list, 5000, net_collect, &net.list_out);
    if (net.bus)
        g_dbus_connection_call(net.bus, NM_BUS, NM_SETTINGS_PATH, NM_BUS ".Settings", "ListConnections", NULL,
                               G_VARIANT_TYPE("(ao)"), G_DBUS_CALL_FLAGS_NONE, 5000, app_cancel, saved_list, NULL);
}

static void net_bus_ready(GObject *src, GAsyncResult *res, gpointer data)
{
    (void)src;
    (void)data;
    net.bus = g_bus_get_finish(res, NULL);
    net.bus_ready = TRUE;
    net_refresh();
}

static void build_network(GtkWidget *card)
{
    static const char *const rescan[] = {"nmcli", "device", "wifi", "rescan", NULL};
    GtkWidget *row;

    gtk_widget_set_size_request(card, 320, -1);
    net.state = heading(card, "Network", 16);
    net.conn = row_new(card, "Connection");
    ellipsize(net.conn.value, 24);
    net.iface = row_new(card, "Interface");
    net.ip = row_new(card, "IPv4");
    net.rate = row_new(card, "Traffic");

    net.wifi_box = vbox(7);
    divider(net.wifi_box);
    net.radio = switch_row(net.wifi_box, "Wi-Fi");
    net.networks_label = label_new("Networks", "key");
    add(net.wifi_box, net.networks_label);
    net.list = vbox(4);
    add(net.wifi_box, net.list);

    net.pw_box = vbox(6);
    net.pw_label = label_new("", "key");
    ellipsize(net.pw_label, 36);
    add(net.pw_box, net.pw_label);
    row = hbox(6);
    net.pw_entry = gtk_password_entry_new();
    gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(net.pw_entry), TRUE);
    gtk_widget_set_hexpand(net.pw_entry, TRUE);
    add(row, net.pw_entry);
    net.pw_join = button_new("Join", G_CALLBACK(on_pw_join), NULL);
    add(row, net.pw_join);
    add(row, button_new("Cancel", G_CALLBACK(on_pw_cancel), NULL));
    add(net.pw_box, row);
    net.pw_error = label_new("", "bad");
    gtk_widget_set_visible(net.pw_error, FALSE);
    add(net.pw_box, net.pw_error);
    gtk_widget_set_visible(net.pw_box, FALSE);
    add(net.wifi_box, net.pw_box);
    gtk_widget_set_visible(net.wifi_box, FALSE);
    add(card, net.wifi_box);

    g_signal_connect(net.pw_entry, "activate", G_CALLBACK(on_pw_join), NULL);
    g_signal_connect(net.radio, "notify::active", G_CALLBACK(on_radio), NULL);
    run_c(rescan, 10000, NULL, NULL);
    g_bus_get(G_BUS_TYPE_SYSTEM, app_cancel, net_bus_ready, NULL);
    refresh_fn = net_refresh;
}

/* ---------- bluetooth ---------- */

typedef struct {
    char *alias, *address;
    gboolean connected;
    int battery;
} BtDevice;

static struct {
    GDBusConnection *bus;
    GtkWidget *alias, *power, *list;
    char *sig;
    GHashTable *busy; /* address -> TRUE while (dis)connecting */
    gboolean powered, querying, syncing;
} bt;

static void bt_device_free(gpointer p)
{
    BtDevice *d = p;
    g_free(d->alias);
    g_free(d->address);
    g_free(d);
}

static int bt_cmp(gconstpointer a, gconstpointer b)
{
    const BtDevice *x = *(BtDevice *const *)a, *y = *(BtDevice *const *)b;
    if (x->connected != y->connected)
        return y->connected - x->connected;
    return g_utf8_collate(x->alias, y->alias);
}

static void bt_action_done(char *out, gpointer data)
{
    (void)out;
    g_hash_table_remove(bt.busy, data);
    g_free(data);
    g_clear_pointer(&bt.sig, g_free);
    refresh();
}

static void on_bt_device(GtkButton *b, gpointer p)
{
    (void)p;
    const char *address = g_object_get_data(G_OBJECT(b), "address");
    gboolean connected = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "connected"));
    const char *argv[] = {"bluetoothctl", connected ? "disconnect" : "connect", address, NULL};

    g_hash_table_add(bt.busy, g_strdup(address));
    g_clear_pointer(&bt.sig, g_free);
    run_argv(argv, 20000, bt_action_done, g_strdup(address));
    refresh();
}

static void on_bt_power(GObject *sw, GParamSpec *ps, gpointer p)
{
    (void)ps;
    (void)p;
    if (bt.syncing)
        return;
    const char *argv[] = {"bluetoothctl", "power", gtk_switch_get_active(GTK_SWITCH(sw)) ? "on" : "off", NULL};
    run_argv(argv, 8000, after_action, NULL);
}

static void bt_render(GPtrArray *devs, const char *adapter, gboolean have_adapter)
{
    GString *sig = g_string_new(NULL);

    set_text(bt.alias, have_adapter ? adapter : "No adapter");
    gtk_widget_set_sensitive(bt.power, have_adapter);
    bt.syncing = TRUE;
    gtk_switch_set_active(GTK_SWITCH(bt.power), bt.powered);
    bt.syncing = FALSE;

    g_ptr_array_sort(devs, bt_cmp);
    g_string_append_printf(sig, "%d%d\n", have_adapter, bt.powered);
    for (guint i = 0; i < devs->len; i++) {
        BtDevice *d = g_ptr_array_index(devs, i);
        g_string_append_printf(sig, "%s\x1f%s\x1f%d%d\x1f%d\n", d->address, d->alias, d->connected,
                               g_hash_table_contains(bt.busy, d->address), d->battery);
    }
    if (!g_strcmp0(bt.sig, sig->str)) {
        g_string_free(sig, TRUE);
        return;
    }
    g_free(bt.sig);
    bt.sig = g_string_free(sig, FALSE);
    clear_box(bt.list);
    for (guint i = 0; i < devs->len; i++) {
        BtDevice *d = g_ptr_array_index(devs, i);
        gboolean busy = g_hash_table_contains(bt.busy, d->address);
        GtkWidget *row = hbox(8), *name = label_new(d->alias, NULL);
        GtkWidget *b = gtk_button_new_with_label(busy ? "…" : d->connected ? "Disconnect" : "Connect");

        ellipsize(name, 20);
        gtk_widget_set_hexpand(name, TRUE);
        add(row, label_new(d->connected ? "●" : "○", d->connected ? "ok" : "dim"));
        add(row, name);
        if (d->battery >= 0) {
            char pct[16];
            snprintf(pct, sizeof pct, "%d%%", d->battery);
            add(row, label_new(pct, "key"));
        }
        gtk_widget_add_css_class(b, "btn");
        gtk_widget_set_sensitive(b, bt.powered && !busy);
        g_object_set_data_full(G_OBJECT(b), "address", g_strdup(d->address), g_free);
        g_object_set_data(G_OBJECT(b), "connected", GINT_TO_POINTER(d->connected));
        g_signal_connect(b, "clicked", G_CALLBACK(on_bt_device), NULL);
        add(row, b);
        add(bt.list, row);
    }
    if (!devs->len)
        add(bt.list, label_new(have_adapter ? "No paired devices" : "Bluetooth unavailable", "dim"));
}

static void bt_objects(GObject *src, GAsyncResult *res, gpointer data)
{
    (void)data;
    GVariant *objs = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, NULL);
    GPtrArray *devs = g_ptr_array_new_with_free_func(bt_device_free);
    char *adapter = NULL;
    gboolean have_adapter = FALSE;

    bt.querying = FALSE;
    bt.powered = FALSE;
    if (objs) {
        GVariantIter *it;
        const char *path;
        GVariant *ifaces;
        g_variant_get(objs, "(a{oa{sa{sv}}})", &it);
        while (g_variant_iter_next(it, "{&o@a{sa{sv}}}", &path, &ifaces)) {
            GVariant *a = g_variant_lookup_value(ifaces, "org.bluez.Adapter1", G_VARIANT_TYPE_VARDICT);
            GVariant *d = g_variant_lookup_value(ifaces, "org.bluez.Device1", G_VARIANT_TYPE_VARDICT);
            GVariant *bat = g_variant_lookup_value(ifaces, "org.bluez.Battery1", G_VARIANT_TYPE_VARDICT);
            if (a && !have_adapter) {
                const char *alias = "Bluetooth";
                have_adapter = TRUE;
                g_variant_lookup(a, "Alias", "&s", &alias);
                g_variant_lookup(a, "Powered", "b", &bt.powered);
                adapter = g_strdup(alias);
            }
            gboolean paired = FALSE, bonded = FALSE;
            if (d) {
                g_variant_lookup(d, "Paired", "b", &paired);
                g_variant_lookup(d, "Bonded", "b", &bonded);
            }
            if (paired || bonded) {
                BtDevice *dev = g_new0(BtDevice, 1);
                const char *alias = NULL, *address = NULL;
                guchar pct;
                g_variant_lookup(d, "Alias", "&s", &alias);
                g_variant_lookup(d, "Address", "&s", &address);
                g_variant_lookup(d, "Connected", "b", &dev->connected);
                dev->address = g_strdup(address ? address : "");
                dev->alias = g_strdup(alias ? alias : dev->address);
                dev->battery = bat && g_variant_lookup(bat, "Percentage", "y", &pct) ? pct : -1;
                if (*dev->address)
                    g_ptr_array_add(devs, dev);
                else
                    bt_device_free(dev);
            }
            g_clear_pointer(&a, g_variant_unref);
            g_clear_pointer(&d, g_variant_unref);
            g_clear_pointer(&bat, g_variant_unref);
            g_variant_unref(ifaces);
        }
        g_variant_iter_free(it);
        g_variant_unref(objs);
    }
    bt_render(devs, adapter, have_adapter);
    g_free(adapter);
    g_ptr_array_free(devs, TRUE);
}

static void bt_refresh(void)
{
    if (!bt.bus || bt.querying)
        return;
    bt.querying = TRUE;
    g_dbus_connection_call(bt.bus, "org.bluez", "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects", NULL,
                           G_VARIANT_TYPE("(a{oa{sa{sv}}})"), G_DBUS_CALL_FLAGS_NONE, 3000, NULL, bt_objects, NULL);
}

static void bt_bus_ready(GObject *src, GAsyncResult *res, gpointer data)
{
    (void)src;
    (void)data;
    bt.bus = g_bus_get_finish(res, NULL);
    if (bt.bus) {
        bt_refresh();
    } else {
        GPtrArray *none = g_ptr_array_new();
        bt_render(none, NULL, FALSE);
        g_ptr_array_free(none, TRUE);
    }
}

static void build_bluetooth(GtkWidget *card)
{
    gtk_widget_set_size_request(card, 310, -1);
    bt.alias = heading(card, "Bluetooth", 18);
    bt.power = switch_row(card, "Power");
    divider(card);
    add(card, label_new("Devices", "key"));
    bt.list = vbox(4);
    add(card, bt.list);
    bt.busy = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    g_signal_connect(bt.power, "notify::active", G_CALLBACK(on_bt_power), NULL);
    g_bus_get(G_BUS_TYPE_SYSTEM, NULL, bt_bus_ready, NULL);
    refresh_fn = bt_refresh;
}

/* ---------- media ---------- */

static struct {
    GtkWidget *status, *title, *artist, *album, *prev, *play, *next;
    gboolean busy;
} media;

static void media_done(char *out, gpointer data)
{
    (void)data;
    char **f = NULL;

    media.busy = FALSE;
    if (out) {
        char *end = strchr(out, '\x1e'); /* the format ends with RS, so newlines inside a field survive */
        if (end)
            *end = '\0';
        f = g_strsplit(out, "\x1f", 5);
        for (char **s = f; *s; s++)
            g_strstrip(g_strdelimit(*s, "\r\n", ' '));
    }
    gboolean have = f && g_strv_length(f) == 5 && (*f[2] || *f[3]);
    if (have) {
        char *status = g_strdup_printf("%s · %s", f[0], f[1]);
        set_text(media.status, status);
        set_text(media.title, *f[2] ? f[2] : "Unknown title");
        set_optional(media.artist, f[3]);
        set_optional(media.album, f[4]);
        g_free(status);
    } else {
        set_text(media.status, "");
        set_text(media.title, "Nothing playing");
        set_optional(media.artist, NULL);
        set_optional(media.album, NULL);
    }
    set_class(media.title, "dim", !have);
    gtk_widget_set_sensitive(media.prev, have);
    gtk_widget_set_sensitive(media.play, have);
    gtk_widget_set_sensitive(media.next, have);
    g_strfreev(f);
}

static void media_refresh(void)
{
    static const char *const argv[] = {
        "playerctl", "metadata", "--format",
        "{{status}}\x1f{{playerName}}\x1f{{title}}\x1f{{artist}}\x1f{{album}}\x1e", NULL};
    if (media.busy)
        return;
    media.busy = TRUE;
    run_argv(argv, 3000, media_done, NULL);
}

static void on_media(GtkButton *b, gpointer cmd)
{
    (void)b;
    const char *argv[] = {"playerctl", cmd, NULL};
    run_argv(argv, 3000, after_action, NULL);
}

static void build_media(GtkWidget *card)
{
    GtkWidget *row = hbox(8);

    gtk_widget_set_size_request(card, 290, -1);
    media.status = heading(card, "Now Playing", 20);
    media.title = label_new("", "primary");
    gtk_label_set_wrap(GTK_LABEL(media.title), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(media.title), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_lines(GTK_LABEL(media.title), 2);
    ellipsize(media.title, 36);
    add(card, media.title);
    media.artist = label_new("", "key");
    ellipsize(media.artist, 36);
    add(card, media.artist);
    media.album = label_new("", "key");
    ellipsize(media.album, 36);
    add(card, media.album);
    divider(card);
    media.prev = button_new("Prev", G_CALLBACK(on_media), (gpointer) "previous");
    media.play = button_new("Play / Pause", G_CALLBACK(on_media), (gpointer) "play-pause");
    media.next = button_new("Next", G_CALLBACK(on_media), (gpointer) "next");
    add(row, media.prev);
    add(row, media.play);
    add(row, media.next);
    add(card, row);
    refresh_fn = media_refresh;
}

/* ---------- calendar ---------- */

static struct {
    GtkWidget *day, *date, *time;
} cal;

static void cal_refresh(void)
{
    GDateTime *now = g_date_time_new_now_local();
    char *day = g_date_time_format(now, "%A"), *date = g_date_time_format(now, "%B %-d, %Y");
    char *time = g_date_time_format(now, "%-I:%M %p");

    set_text(cal.day, day);
    set_text(cal.date, date);
    set_text(cal.time, time);
    g_free(day);
    g_free(date);
    g_free(time);
    g_date_time_unref(now);
}

static void build_calendar(GtkWidget *card)
{
    GtkWidget *top = hbox(8), *row = hbox(8);

    gtk_widget_set_size_request(card, 290, -1);
    cal.day = label_new("", "heading");
    gtk_widget_set_hexpand(cal.day, TRUE);
    cal.time = label_new("", "clock");
    add(top, cal.day);
    add(top, cal.time);
    add(card, top);
    cal.date = label_new("", "key");
    add(row, cal.date);
    add(card, row);
    divider(card);
    add(card, gtk_calendar_new());
    refresh_fn = cal_refresh;
}

/* ---------- windows ---------- */

static gboolean on_key(GtkEventControllerKey *c, guint keyval, guint code, GdkModifierType state, gpointer d)
{
    (void)c;
    (void)code;
    (void)state;
    (void)d;
    if (keyval != GDK_KEY_Escape)
        return FALSE;
    popup_quit();
    return TRUE;
}

static void on_active(GObject *w, GParamSpec *ps, gpointer d)
{
    (void)ps;
    (void)d;
    if (gtk_window_is_active(GTK_WINDOW(w)))
        was_active = TRUE;
    else if (was_active)
        popup_quit(); /* another surface took the keyboard (e.g. the launcher) */
}

static void on_outside(GtkGestureClick *g, int n, double x, double y, gpointer d)
{
    (void)g;
    (void)n;
    (void)x;
    (void)y;
    (void)d;
    popup_quit();
}

static gboolean on_close(GtkWindow *w, gpointer d)
{
    (void)w;
    (void)d;
    popup_quit();
    return TRUE;
}

static gboolean on_signal(gpointer d)
{
    (void)d;
    popup_quit();
    return G_SOURCE_CONTINUE;
}

static gboolean on_tick(gpointer d)
{
    (void)d;
    refresh();
    return G_SOURCE_CONTINUE;
}

/* A second sample shortly after opening, so CPU and traffic rates show at once. */
static gboolean on_first_delta(gpointer d)
{
    (void)d;
    delta_src = 0;
    refresh();
    return G_SOURCE_REMOVE;
}

/* Transparent surface under the popup that covers everything below the bar. */
static GtkWidget *catcher_new(void)
{
    GtkWidget *w = gtk_window_new();
    GtkGesture *click = gtk_gesture_click_new();

    gtk_layer_init_for_window(GTK_WINDOW(w));
    gtk_layer_set_namespace(GTK_WINDOW(w), "waybar-popup-catcher");
    gtk_layer_set_layer(GTK_WINDOW(w), GTK_LAYER_SHELL_LAYER_TOP);
    for (int e = 0; e < GTK_LAYER_SHELL_EDGE_ENTRY_NUMBER; e++)
        gtk_layer_set_anchor(GTK_WINDOW(w), e, TRUE);
    gtk_layer_set_exclusive_zone(GTK_WINDOW(w), 0); /* stays clear of the bar so its buttons still work */
    gtk_layer_set_keyboard_mode(GTK_WINDOW(w), GTK_LAYER_SHELL_KEYBOARD_MODE_NONE);
    gtk_widget_add_css_class(w, "catcher");
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), 0);
    g_signal_connect(click, "pressed", G_CALLBACK(on_outside), NULL);
    gtk_widget_add_controller(w, GTK_EVENT_CONTROLLER(click));
    g_signal_connect(w, "close-request", G_CALLBACK(on_close), NULL);
    return w;
}

static GtkWidget *popup_new(void)
{
    static void (*const builders[MODE_COUNT])(GtkWidget *) = {build_system,    build_audio, build_network,
                                                               build_bluetooth, build_media, build_calendar};
    GtkWidget *w = gtk_window_new(), *card = vbox(7);
    GtkEventController *keys = gtk_event_controller_key_new();

    gtk_layer_init_for_window(GTK_WINDOW(w));
    gtk_layer_set_namespace(GTK_WINDOW(w), "waybar-popup");
    gtk_layer_set_layer(GTK_WINDOW(w), GTK_LAYER_SHELL_LAYER_OVERLAY);
    gtk_layer_set_anchor(GTK_WINDOW(w), GTK_LAYER_SHELL_EDGE_TOP, TRUE);
    gtk_layer_set_anchor(GTK_WINDOW(w), GTK_LAYER_SHELL_EDGE_RIGHT, mode != MODE_MEDIA);
    gtk_layer_set_margin(GTK_WINDOW(w), GTK_LAYER_SHELL_EDGE_TOP, BAR_GAP);
    gtk_layer_set_margin(GTK_WINDOW(w), GTK_LAYER_SHELL_EDGE_RIGHT, EDGE_GAP);
    gtk_layer_set_exclusive_zone(GTK_WINDOW(w), -1); /* margins count from the screen edge, not below the bar */
    gtk_layer_set_keyboard_mode(GTK_WINDOW(w), GTK_LAYER_SHELL_KEYBOARD_MODE_EXCLUSIVE);
    gtk_widget_add_css_class(w, "popup");
    gtk_widget_add_css_class(card, "card");
    builders[mode](card);
    gtk_window_set_child(GTK_WINDOW(w), card);

    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(on_key), NULL);
    gtk_widget_add_controller(w, keys);
    g_signal_connect(w, "notify::is-active", G_CALLBACK(on_active), NULL);
    g_signal_connect(w, "close-request", G_CALLBACK(on_close), NULL);
    return w;
}

int main(int argc, char **argv)
{
    int m = MODE_COUNT;

    for (int i = 0; argc == 2 && i < MODE_COUNT; i++)
        if (!strcmp(argv[1], mode_names[i]))
            m = i;
    if (m == MODE_COUNT) {
        fprintf(stderr, "usage: waybar-popup system|audio|network|bluetooth|media|calendar\n");
        return 2;
    }
    mode = m;
    audio_helper = g_build_filename(g_get_user_config_dir(), "waybar", "scripts", "audio-status.py", NULL);
    g_unix_signal_add(SIGTERM, on_signal, NULL);
    g_unix_signal_add(SIGINT, on_signal, NULL);
    g_unix_signal_add(SIGHUP, on_signal, NULL);
    Take take = instance_take();
    if (take == TAKE_TOGGLED)
        return 0;
    if (take == TAKE_FAIL)
        return 1;

    app_cancel = g_cancellable_new();
    gtk_init();
    if (!gtk_layer_is_supported()) {
        fprintf(stderr, "waybar-popup: the compositor does not support wlr-layer-shell\n");
        instance_release();
        return 1;
    }
    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_string(css, CSS);
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css),
                                               GTK_STYLE_PROVIDER_PRIORITY_USER);

    loop = g_main_loop_new(NULL, FALSE);
    GtkWidget *catcher = catcher_new(), *popup = popup_new();
    gtk_window_present(GTK_WINDOW(catcher));
    gtk_window_present(GTK_WINDOW(popup));
    refresh();
    delta_src = g_timeout_add(300, on_first_delta, NULL);
    tick_src = g_timeout_add(TICK_MS, on_tick, NULL);
    if (!closing)
        g_main_loop_run(loop);

    /* Shutdown: free the socket for the next popup, drop secrets, then stop every timer and helper. */
    instance_release();
    net_shutdown();
    if (delta_src)
        g_source_remove(delta_src);
    g_source_remove(tick_src);
    g_cancellable_cancel(app_cancel);
    runs_kill();
    return 0;
}
