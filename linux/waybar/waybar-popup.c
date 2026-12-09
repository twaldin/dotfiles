/*
 * waybar-popup: native Void Ink dropdowns for Waybar on Niri.
 *
 *   waybar-popup system|audio|network|bluetooth|media|calendar
 *
 * Only one popup runs at a time. The running instance writes "PID MODE" to
 * $XDG_RUNTIME_DIR/waybar-popup.pid; running the same mode again closes it and
 * a different mode replaces it. Esc, or a click anywhere below the bar, closes
 * it. Every command runs from an argv array through GSubprocess with a
 * deadline, so no device, SSID or track name ever reaches a shell.
 *
 * Build: linux/waybar/build-popup.sh
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/statvfs.h>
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
static char *pid_path;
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
    if (loop)
        g_main_loop_quit(loop);
}

/* ---------- single instance ---------- */

/* True when pid is a running (not zombie) waybar-popup. */
static gboolean is_live_popup(int pid)
{
    char path[64], *stat = NULL;
    gboolean live = FALSE;

    snprintf(path, sizeof path, "/proc/%d/stat", pid);
    if (!g_file_get_contents(path, &stat, NULL, NULL))
        return FALSE;
    const char *lp = strchr(stat, '('), *rp = strrchr(stat, ')');
    if (lp && rp && rp[1] == ' ' && rp[2] != 'Z' && rp[2] != 'X')
        live = (size_t)(rp - lp - 1) == strlen("waybar-popup") && strncmp(lp + 1, "waybar-popup", 12) == 0;
    g_free(stat);
    return live;
}

/* Closes any running popup. Returns FALSE when that popup showed our mode (a toggle-close). */
static gboolean instance_take(void)
{
    char *lock_path = g_build_filename(g_get_user_runtime_dir(), "waybar-popup.lock", NULL);
    int lock = open(lock_path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    gboolean show = TRUE;
    char *text = NULL;

    g_free(lock_path);
    if (lock >= 0)
        flock(lock, LOCK_EX);
    if (g_file_get_contents(pid_path, &text, NULL, NULL)) {
        int pid = 0;
        char old_mode[16] = "";
        if (sscanf(text, "%d %15s", &pid, old_mode) >= 1 && pid > 0 && pid != getpid() && is_live_popup(pid)) {
            kill(pid, SIGTERM);
            for (int i = 0; i < 100 && is_live_popup(pid); i++)
                g_usleep(10000);
            if (is_live_popup(pid)) {
                kill(pid, SIGKILL);
                for (int i = 0; i < 50 && is_live_popup(pid); i++)
                    g_usleep(10000);
            }
            show = strcmp(old_mode, mode_names[mode]) != 0;
        }
        g_free(text);
    }
    if (show) {
        char *line = g_strdup_printf("%d %s\n", getpid(), mode_names[mode]);
        g_file_set_contents(pid_path, line, -1, NULL);
        g_free(line);
    } else {
        unlink(pid_path);
    }
    if (lock >= 0)
        close(lock);
    return show;
}

static void instance_release(void)
{
    char *text = NULL;
    int pid = 0;

    if (g_file_get_contents(pid_path, &text, NULL, NULL) && sscanf(text, "%d", &pid) == 1 && pid == getpid())
        unlink(pid_path);
    g_free(text);
}

/* ---------- bounded async subprocesses ---------- */

typedef void (*RunDone)(char *out, gpointer data); /* out is NULL when the command failed */

typedef struct {
    RunDone done;
    gpointer data;
    GSubprocess *proc;
    guint timer;
} Run;

static gboolean run_expired(gpointer p)
{
    Run *run = p;
    run->timer = 0;
    g_subprocess_force_exit(run->proc);
    return G_SOURCE_REMOVE;
}

static void run_finished(GObject *src, GAsyncResult *res, gpointer p)
{
    Run *run = p;
    char *out = NULL;
    gboolean ok = g_subprocess_communicate_utf8_finish(G_SUBPROCESS(src), res, &out, NULL, NULL) &&
                  g_subprocess_get_successful(run->proc);

    if (run->timer)
        g_source_remove(run->timer);
    if (run->done)
        run->done(ok ? (out ? out : (char *)"") : NULL, run->data);
    g_free(out);
    g_object_unref(run->proc);
    g_free(run);
}

/* Runs argv without a shell; kills it after timeout_ms. done may be NULL. */
static void run_argv(const char *const *argv, guint timeout_ms, RunDone done, gpointer data)
{
    GSubprocessFlags flags = G_SUBPROCESS_FLAGS_STDERR_SILENCE |
                             (done ? G_SUBPROCESS_FLAGS_STDOUT_PIPE : G_SUBPROCESS_FLAGS_STDOUT_SILENCE);
    GSubprocess *proc = g_subprocess_newv(argv, flags, NULL);

    if (!proc) {
        if (done)
            done(NULL, data);
        return;
    }
    Run *run = g_new0(Run, 1);
    run->done = done;
    run->data = data;
    run->proc = proc;
    run->timer = g_timeout_add(timeout_ms, run_expired, run);
    g_subprocess_communicate_utf8_async(proc, NULL, NULL, run_finished, run);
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
    run_argv(argv, 5000, NULL, NULL);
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
    run_argv(argv, 4000, audio_done, NULL);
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

typedef struct {
    char *ssid;
    int signal;
    gboolean in_use, secure, saved;
} Wifi;

static struct {
    GtkWidget *state, *wifi_box, *radio, *networks_label, *list, *pw_box, *pw_label, *pw_entry, *pw_join, *pw_error;
    Row conn, iface, ip, rate;
    char *dev_out, *radio_out, *list_out, *conn_out;
    int pending;
    char *rate_iface, *wifi_iface, *sig, *busy_ssid, *pw_ssid;
    guint64 rx, tx;
    gint64 rate_t;
    gboolean syncing;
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

static void net_connect_done(char *out, gpointer data)
{
    gboolean with_password = GPOINTER_TO_INT(data);

    g_clear_pointer(&net.busy_ssid, g_free);
    if (with_password) {
        gtk_widget_set_sensitive(net.pw_box, TRUE);
        if (out) {
            g_clear_pointer(&net.pw_ssid, g_free);
            gtk_widget_set_visible(net.pw_box, FALSE);
        } else {
            set_optional(net.pw_error, "Could not join. Check the password.");
        }
    }
    g_clear_pointer(&net.sig, g_free); /* rebuild the list without the busy marker */
    refresh();
}

static void net_connect(const char *ssid, const char *password)
{
    g_free(net.busy_ssid);
    net.busy_ssid = g_strdup(ssid);
    g_clear_pointer(&net.sig, g_free);
    if (password) {
        const char *argv[] = {"nmcli", "--wait", "20", "device", "wifi", "connect", ssid, "password", password, NULL};
        run_argv(argv, 25000, net_connect_done, GINT_TO_POINTER(TRUE));
    } else {
        const char *argv[] = {"nmcli", "--wait", "20", "device", "wifi", "connect", ssid, NULL};
        run_argv(argv, 25000, net_connect_done, GINT_TO_POINTER(FALSE));
    }
    refresh();
}

static void on_wifi_row(GtkButton *b, gpointer p)
{
    (void)p;
    const char *ssid = g_object_get_data(G_OBJECT(b), "ssid");
    gboolean in_use = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "in-use"));
    gboolean needs_password = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "needs-password"));

    if (in_use && net.wifi_iface) {
        const char *argv[] = {"nmcli", "device", "disconnect", net.wifi_iface, NULL};
        run_argv(argv, 10000, after_action, NULL);
    } else if (needs_password) {
        char *text = g_strdup_printf("Password for %s", ssid);
        g_free(net.pw_ssid);
        net.pw_ssid = g_strdup(ssid);
        set_text(net.pw_label, text);
        g_free(text);
        gtk_editable_set_text(GTK_EDITABLE(net.pw_entry), "");
        set_optional(net.pw_error, NULL);
        gtk_widget_set_visible(net.pw_box, TRUE);
        gtk_widget_grab_focus(net.pw_entry);
    } else {
        net_connect(ssid, NULL);
    }
}

static void on_pw_join(GtkWidget *w, gpointer p)
{
    (void)w;
    (void)p;
    const char *pw = gtk_editable_get_text(GTK_EDITABLE(net.pw_entry));
    if (!net.pw_ssid || !*pw)
        return;
    set_optional(net.pw_error, NULL);
    gtk_widget_set_sensitive(net.pw_box, FALSE);
    net_connect(net.pw_ssid, pw);
}

static void on_pw_cancel(GtkButton *b, gpointer p)
{
    (void)b;
    (void)p;
    g_clear_pointer(&net.pw_ssid, g_free);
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
    run_argv(argv, 8000, after_action, NULL);
}

static void wifi_free(gpointer p)
{
    Wifi *w = p;
    g_free(w->ssid);
    g_free(w);
}

static int wifi_cmp(gconstpointer a, gconstpointer b)
{
    const Wifi *x = *(Wifi *const *)a, *y = *(Wifi *const *)b;
    if (x->in_use != y->in_use)
        return y->in_use - x->in_use;
    return y->signal - x->signal;
}

static void net_list(gboolean enabled)
{
    GHashTable *saved = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    GHashTable *by_ssid = g_hash_table_new(g_str_hash, g_str_equal);
    GPtrArray *nets = g_ptr_array_new_with_free_func(wifi_free);
    GString *sig = g_string_new(enabled ? "on\n" : "off\n");
    char **lines;

    lines = g_strsplit(net.conn_out ? net.conn_out : "", "\n", -1);
    for (char **l = lines; *l; l++) {
        GPtrArray *f = nm_fields(*l);
        if (f->len >= 2 && !strcmp(g_ptr_array_index(f, 1), "802-11-wireless"))
            g_hash_table_add(saved, g_strdup(g_ptr_array_index(f, 0)));
        g_ptr_array_free(f, TRUE);
    }
    g_strfreev(lines);

    lines = g_strsplit(enabled && net.list_out ? net.list_out : "", "\n", -1);
    for (char **l = lines; *l; l++) {
        GPtrArray *f = nm_fields(*l);
        const char *ssid = f->len >= 4 ? g_ptr_array_index(f, 3) : "";
        if (*ssid) {
            Wifi *w = g_hash_table_lookup(by_ssid, ssid);
            if (!w) {
                w = g_new0(Wifi, 1);
                w->ssid = g_strdup(ssid);
                w->saved = g_hash_table_contains(saved, ssid);
                g_ptr_array_add(nets, w);
                g_hash_table_insert(by_ssid, w->ssid, w);
            }
            w->signal = MAX(w->signal, atoi(g_ptr_array_index(f, 1)));
            w->in_use |= !strcmp(g_ptr_array_index(f, 0), "*");
            const char *security = g_ptr_array_index(f, 2);
            w->secure |= *security && strcmp(security, "--") != 0;
        }
        g_ptr_array_free(f, TRUE);
    }
    g_strfreev(lines);
    g_ptr_array_sort(nets, wifi_cmp);
    if (nets->len > 8)
        g_ptr_array_set_size(nets, 8);

    for (guint i = 0; i < nets->len; i++) {
        Wifi *w = g_ptr_array_index(nets, i);
        g_string_append_printf(sig, "%s\x1f%d%d%d%d%d\n", w->ssid, wifi_bars(w->signal), w->in_use, w->secure,
                               w->saved, !g_strcmp0(net.busy_ssid, w->ssid));
    }
    if (g_strcmp0(net.sig, sig->str)) {
        g_free(net.sig);
        net.sig = g_string_free(sig, FALSE);
        sig = NULL;
        clear_box(net.list);
        for (guint i = 0; i < nets->len; i++) {
            Wifi *w = g_ptr_array_index(nets, i);
            gboolean busy = !g_strcmp0(net.busy_ssid, w->ssid);
            GtkWidget *row = hbox(8), *name = label_new(w->ssid, NULL);
            GtkWidget *b = gtk_button_new_with_label(busy ? "…" : w->in_use ? "Disconnect" : "Connect");

            ellipsize(name, 18);
            gtk_widget_set_hexpand(name, TRUE);
            gtk_widget_add_css_class(b, "btn");
            gtk_widget_set_sensitive(b, !busy);
            g_object_set_data_full(G_OBJECT(b), "ssid", g_strdup(w->ssid), g_free);
            g_object_set_data(G_OBJECT(b), "in-use", GINT_TO_POINTER(w->in_use));
            g_object_set_data(G_OBJECT(b), "needs-password", GINT_TO_POINTER(w->secure && !w->saved));
            g_signal_connect(b, "clicked", G_CALLBACK(on_wifi_row), NULL);
            add(row, bars_new(wifi_bars(w->signal)));
            add(row, name);
            add(row, label_new(w->secure ? "" : "", "key"));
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
    g_hash_table_destroy(by_ssid);
    g_hash_table_destroy(saved);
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

static void net_collect(char *out, gpointer slot)
{
    char **dst = slot;
    g_free(*dst);
    *dst = g_strdup(out);
    if (--net.pending == 0)
        net_render();
}

static void net_refresh(void)
{
    static const char *const dev[] = {"nmcli", "-t", "-f", "DEVICE,TYPE,STATE,CONNECTION", "device", NULL};
    static const char *const radio[] = {"nmcli", "-t", "-f", "WIFI", "radio", NULL};
    static const char *const list[] = {"nmcli", "-t", "-f", "IN-USE,SIGNAL,SECURITY,SSID", "device", "wifi",
                                       "list", "--rescan", "no", NULL};
    static const char *const conns[] = {"nmcli", "-t", "-f", "NAME,TYPE", "connection", "show", NULL};

    if (net.pending)
        return;
    net.pending = 4;
    run_argv(dev, 5000, net_collect, &net.dev_out);
    run_argv(radio, 5000, net_collect, &net.radio_out);
    run_argv(list, 5000, net_collect, &net.list_out);
    run_argv(conns, 5000, net_collect, &net.conn_out);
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
    run_argv(rescan, 10000, NULL, NULL);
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
        char *nl = strchr(out, '\n');
        if (nl)
            *nl = '\0';
        f = g_strsplit(out, "\x1f", 5);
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
        "playerctl", "metadata", "--format", "{{status}}\x1f{{playerName}}\x1f{{title}}\x1f{{artist}}\x1f{{album}}", NULL};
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
    pid_path = g_build_filename(g_get_user_runtime_dir(), "waybar-popup.pid", NULL);
    audio_helper = g_build_filename(g_get_user_config_dir(), "waybar", "scripts", "audio-status.py", NULL);
    g_unix_signal_add(SIGTERM, on_signal, NULL);
    g_unix_signal_add(SIGINT, on_signal, NULL);
    g_unix_signal_add(SIGHUP, on_signal, NULL);
    if (!instance_take())
        return 0;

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
    g_timeout_add(300, on_first_delta, NULL);
    g_timeout_add(TICK_MS, on_tick, NULL);
    g_main_loop_run(loop);

    instance_release();
    return 0;
}
