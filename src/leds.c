#include "leds.h"
#include "disk_stats.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <glob.h>
#include <sys/stat.h>
#include <sys/types.h>

/* Where the static-variant tools live. On Proxmox/Debian they are in
 * /usr/local/bin; on TrueNAS and Unraid /usr is read-only, so the tarball
 * installs onto a pool or the flash drive instead and we have to go find
 * it (or be told through UG_PANELD_LEDS_DIR). */
#define MON_PIDFILE "/var/run/ugreen-leds-mon.pid"
static char cli_path[512] = "/usr/local/bin/ugreen_leds_cli";
static char static_script[512] = "/usr/local/bin/ugreen-leds-static";

enum { BACKEND_NONE, BACKEND_SYSFS, BACKEND_CLI };

static int backend = BACKEND_NONE;
static int user_on = 1;          /* persisted master switch */
static int night_on = 0;         /* persisted night mode */
static int night_override = 0;   /* "on anyway" until the current window ends */
static int night_active_now = 0;
static int applied_state = -1;   /* last state written to the hardware */
static int start_min = 21 * 60;
static int end_min = 8 * 60;
/* sized for the worst-case "%02d" expansion so -Wformat-truncation is happy */
static char window_str[48] = "21:00-08:00";
static int identify_secs = 10;
static time_t identify_until[BAY_COUNT + 1];  /* per bay, 0 = not blinking */

static const char *sysfs_leds[] = {
    "power", "network_stat", "network_stat2",
    "disk1", "disk2", "disk3", "disk4", "disk5", "disk6",
};
#define SYSFS_LED_COUNT (sizeof(sysfs_leds) / sizeof(sysfs_leds[0]))

static int path_exists(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0;
}

/* An install directory holds the CLI and, for a complete one, the start.sh
 * that applies the configured colors. The search insists on a complete
 * install (require_script) so a bare CLI sitting in /usr/local/bin cannot
 * shadow the real install on a pool or the Unraid flash drive — that would
 * cost us the start script and reset the user's colors on every "on". */
static int try_leds_dir(const char *dir, int require_script)
{
    char cli[512], script[512];
    if (snprintf(cli, sizeof(cli), "%s/ugreen_leds_cli", dir) >= (int)sizeof(cli))
        return 0;
    if (access(cli, X_OK) != 0) return 0;
    int have_script = snprintf(script, sizeof(script), "%s/start.sh", dir)
                          < (int)sizeof(script) && path_exists(script);
    if (require_script && !have_script) return 0;
    snprintf(cli_path, sizeof(cli_path), "%s", cli);
    if (have_script) snprintf(static_script, sizeof(static_script), "%s", script);
    return 1;
}

static void locate_cli(void)
{
    /* A complete install is already known; nothing left to look for. */
    if (access(cli_path, X_OK) == 0 && path_exists(static_script)) return;

    /* leds_tick() re-probes every second, so do not walk the pools that
     * often. A bare CLI in /usr/local/bin stays the fallback throughout. */
    static time_t last_scan = 0;
    time_t now = time(NULL);
    if (last_scan && now - last_scan < 10) return;
    last_scan = now;

    const char *env = getenv("UG_PANELD_LEDS_DIR");
    if (env && env[0] && try_leds_dir(env, 0)) return;   /* explicit wins outright */

    if (try_leds_dir("/boot/config/ugreen-leds", 1)) return;  /* Unraid flash */

    glob_t g;
    if (glob("/mnt/*/*/ugreen_leds_cli", 0, NULL, &g) == 0) {
        for (size_t i = 0; i < g.gl_pathc; i++) {
            char dir[512];
            snprintf(dir, sizeof(dir), "%s", g.gl_pathv[i]);
            char *slash = strrchr(dir, '/');
            if (!slash) continue;
            *slash = '\0';
            if (try_leds_dir(dir, 1)) break;
        }
        globfree(&g);
    }
}

/* The static-variant activity monitor keeps writing to the LEDs, so it has
 * to stop before "off" — otherwise the next disk burst lights them again.
 * The pid is cross-checked against the process name: the monitor does not
 * always get to clean up its pid file, and we must not signal a stranger
 * that inherited the pid. UGREEN_LEDS_PIDFILE overrides the location, the
 * same knob the monitor itself reads. */
static void stop_activity_monitor(void)
{
    const char *pidfile = getenv("UGREEN_LEDS_PIDFILE");
    if (!pidfile || !pidfile[0]) pidfile = MON_PIDFILE;
    FILE *f = fopen(pidfile, "r");
    if (!f) return;
    int pid = 0;
    int got = fscanf(f, "%d", &pid);
    fclose(f);
    if (got != 1 || pid <= 1) return;

    char path[64], buf[512];
    snprintf(path, sizeof(path), "/proc/%d/cmdline", pid);
    f = fopen(path, "r");
    if (!f) return;
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    for (size_t i = 0; i + 1 < n; i++)      /* cmdline is NUL-separated */
        if (buf[i] == '\0') buf[i] = ' ';
    if (strstr(buf, "ugreen-leds-mon"))
        kill((pid_t)pid, SIGTERM);
}

static int parse_hhmm(const char *s, int fallback)
{
    int h = 0, m = 0;
    if (!s || sscanf(s, "%d:%d", &h, &m) < 1) return fallback;
    if (h < 0 || h > 23 || m < 0 || m > 59) return fallback;
    return h * 60 + m;
}

static int detect_backend(void)
{
    if (path_exists("/sys/class/leds/power/brightness") &&
        path_exists("/sys/class/leds/disk1/brightness"))
        return BACKEND_SYSFS;
    /* Module loaded but LEDs not registered yet (probe still pending at
     * boot): claim sysfs anyway — never race the kernel driver with the
     * CLI. The writes are no-ops until the LEDs appear. */
    if (path_exists("/sys/module/led_ugreen"))
        return BACKEND_SYSFS;
    locate_cli();
    if (access(cli_path, X_OK) == 0)
        return BACKEND_CLI;
    return BACKEND_NONE;
}

static void sysfs_write(const char *led, const char *attr, const char *val)
{
    char path[128];
    snprintf(path, sizeof(path), "/sys/class/leds/%s/%s", led, attr);
    FILE *f = fopen(path, "w");
    if (!f) return;
    fputs(val, f);
    fclose(f);
}

static int sysfs_read_int(const char *led, const char *attr)
{
    char path[128];
    snprintf(path, sizeof(path), "/sys/class/leds/%s/%s", led, attr);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    int v = -1;
    if (fscanf(f, "%d", &v) != 1) v = -1;
    fclose(f);
    return v;
}

static void run(const char *cmd)
{
    if (system(cmd) != 0)
        fprintf(stderr, "leds: command failed: %s\n", cmd);
}

static void load_colors(leds_colors_t *c);

static void apply(int on)
{
    if (backend == BACKEND_NONE || applied_state == on) return;
    applied_state = on;
    fprintf(stderr, "leds: %s (backend: %s)\n", on ? "on" : "off",
            backend == BACKEND_SYSFS ? "sysfs" : "cli");

    if (backend == BACKEND_SYSFS) {
        if (on) {
            /* The monitors restore triggers, colors and brightness.
             * diskiomon Requires= the probe unit, so ordering is safe. */
            run("systemctl start ugreen-diskiomon.service 2>/dev/null; "
                "systemctl restart ugreen-idx-netled.service 2>/dev/null");
            /* Belt and braces: light the power LED directly too, so "on"
             * is visible (and the drift check stable) even when the
             * ugreen-idx-netled unit is missing on this install. */
            sysfs_write("power", "trigger", "none");
            leds_colors_t c;
            load_colors(&c);
            sysfs_write("power", "color", c.power);
            sysfs_write("power", "brightness", "160");
        } else {
            /* Stop the disk monitor first so nothing re-lights the LEDs,
             * then kill triggers (netdev keeps blinking otherwise). */
            run("systemctl stop ugreen-diskiomon.service 2>/dev/null");
            for (size_t i = 0; i < SYSFS_LED_COUNT; i++) {
                sysfs_write(sysfs_leds[i], "trigger", "none");
                sysfs_write(sysfs_leds[i], "brightness", "0");
            }
        }
    } else { /* BACKEND_CLI */
        char cmd[1100];
        if (on) {
            /* start.sh re-applies the configured colors and brings the
             * activity monitor back; the bare CLI can only light them. */
            if (path_exists(static_script))
                snprintf(cmd, sizeof(cmd), "sh %s >/dev/null 2>&1", static_script);
            else
                snprintf(cmd, sizeof(cmd),
                         "UGREEN_MODEL=idx6011 %s all -on >/dev/null 2>&1", cli_path);
        } else {
            stop_activity_monitor();
            snprintf(cmd, sizeof(cmd),
                     "UGREEN_MODEL=idx6011 %s all -off >/dev/null 2>&1", cli_path);
        }
        run(cmd);
    }
}

static int in_window(const struct tm *tm)
{
    if (start_min == end_min) return 1;   /* a window of 24 h: never lit */
    int t = tm->tm_hour * 60 + tm->tm_min;
    if (start_min < end_min)
        return t >= start_min && t < end_min;
    return t >= start_min || t < end_min; /* window crosses midnight */
}

static int effective(void)
{
    return user_on && !(night_on && night_active_now && !night_override);
}

/* ---- configurable colors (the three the UI exposes) --------------------
 *
 * Both backends already keep their colors in a shell-style config, and the
 * key names are deliberately the same in each: the kernel-module setup uses
 * /etc/ugreen-leds.conf, the static install uses the ugreen-leds-mon.conf
 * next to its start.sh. So editing means rewriting one KEY="R G B" line and
 * telling whoever owns the LEDs to re-read it. */

static leds_colors_t color_cache;
static int  colors_loaded = 0;
static time_t colors_read_at = 0;

/* The config to edit, or NULL when we have nothing to write to. */
static const char *colors_conf_path(char *buf, size_t n)
{
    if (backend == BACKEND_SYSFS) {
        snprintf(buf, n, "%s", "/etc/ugreen-leds.conf");
        return path_exists(buf) ? buf : NULL;
    }
    if (backend == BACKEND_CLI && path_exists(static_script)) {
        snprintf(buf, n, "%s", static_script);
        char *slash = strrchr(buf, '/');
        if (!slash) return NULL;
        size_t used = (size_t)(slash + 1 - buf);
        if (used >= n) return NULL;
        snprintf(slash + 1, n - used, "ugreen-leds-mon.conf");
        return buf;
    }
    return NULL;
}

/* KEY="R G B" / KEY=R G B, ignoring a trailing comment. Leaves out untouched
 * when the line is a different key. */
static void parse_color_line(const char *line, const char *key,
                             char *out, size_t n)
{
    size_t klen = strlen(key);
    if (strncmp(line, key, klen) != 0 || line[klen] != '=') return;
    const char *v = line + klen + 1;
    while (*v == ' ' || *v == '"' || *v == 39) v++;
    size_t i = 0;
    while (*v && *v != '"' && *v != 39 && *v != 10 && *v != '#' && i + 1 < n)
        out[i++] = *v++;
    while (i > 0 && out[i - 1] == ' ') i--;
    out[i] = 0;
}

static void load_colors(leds_colors_t *c)
{
    snprintf(c->power,  sizeof(c->power),  "%s", "255 255 255");
    snprintf(c->disk,   sizeof(c->disk),   "%s", "255 255 255");
    snprintf(c->netdev, sizeof(c->netdev), "%s", "255 255 255");

    char path[600];
    if (!colors_conf_path(path, sizeof(path))) return;
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        parse_color_line(line, "COLOR_POWER",         c->power,  sizeof(c->power));
        parse_color_line(line, "COLOR_DISK_HEALTH",   c->disk,   sizeof(c->disk));
        parse_color_line(line, "COLOR_NETDEV_NORMAL", c->netdev, sizeof(c->netdev));
    }
    fclose(f);
}

int leds_colors_supported(void)
{
    char path[600];
    return colors_conf_path(path, sizeof(path)) != NULL;
}

void leds_get_colors(leds_colors_t *out)
{
    time_t now = time(NULL);
    if (!colors_loaded || now - colors_read_at >= 5) {
        load_colors(&color_cache);
        colors_loaded = 1;
        colors_read_at = now;
    }
    *out = color_cache;
}

/* Stream the config through a temp file, replacing the three keys and
 * appending whichever were missing, then rename over the original so a
 * reader never sees a half-written file. */
static int write_colors(const char *path, const leds_colors_t *c)
{
    const char *keys[3] = { "COLOR_POWER", "COLOR_DISK_HEALTH", "COLOR_NETDEV_NORMAL" };
    const char *vals[3] = { c->power, c->disk, c->netdev };
    int written[3] = { 0, 0, 0 };

    char tmp[620];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *w = fopen(tmp, "w");
    if (!w) return -1;

    FILE *r = fopen(path, "r");
    if (r) {
        char line[512];
        while (fgets(line, sizeof(line), r)) {
            int replaced = 0;
            for (int i = 0; i < 3; i++) {
                size_t klen = strlen(keys[i]);
                if (strncmp(line, keys[i], klen) == 0 && line[klen] == '=') {
                    fprintf(w, "%s=\"%s\"\n", keys[i], vals[i]);
                    written[i] = 1;
                    replaced = 1;
                    break;
                }
            }
            if (!replaced) fputs(line, w);
        }
        fclose(r);
    }
    for (int i = 0; i < 3; i++)
        if (!written[i]) fprintf(w, "%s=\"%s\"\n", keys[i], vals[i]);

    if (fclose(w) != 0) { unlink(tmp); return -1; }
    if (rename(tmp, path) != 0) { unlink(tmp); return -1; }
    return 0;
}

int leds_set_colors(const leds_colors_t *c)
{
    char path[600];
    if (!colors_conf_path(path, sizeof(path))) return -1;
    if (write_colors(path, c) != 0) {
        fprintf(stderr, "leds: cannot write %s\n", path);
        return -1;
    }
    color_cache = *c;
    colors_loaded = 1;
    colors_read_at = time(NULL);

    /* Only push them to the hardware when the LEDs are supposed to be lit;
     * otherwise a color change at night would light up the whole front. */
    if (!effective()) return 0;

    if (backend == BACKEND_SYSFS) {
        run("systemctl restart ugreen-diskiomon.service 2>/dev/null; "
            "systemctl restart ugreen-idx-netled.service 2>/dev/null");
        sysfs_write("power", "color", color_cache.power);
    } else if (backend == BACKEND_CLI && path_exists(static_script)) {
        char cmd[620];
        snprintf(cmd, sizeof(cmd), "sh %s >/dev/null 2>&1", static_script);
        run(cmd);
    }
    return 0;
}

/* ---- locate a bay from the front ---------------------------------------
 *
 * The LED names follow the Pro's front in both the kernel module and the CLI.
 * The non-Pro has one LAN LED fewer, so there its bay 1 is the "second LAN"
 * LED and every other bay sits one name lower. */
static void bay_led_name(int bay, int sysfs, char *out, size_t n)
{
    if (disk_stats_bay_layout() == BAY_LAYOUT_NONPRO) {
        if (bay == 1) snprintf(out, n, "%s", sysfs ? "network_stat2" : "netdev2");
        else          snprintf(out, n, "disk%d", bay - 1);
    } else {
        snprintf(out, n, "disk%d", bay);
    }
}

int leds_can_identify(void)
{
    return backend != BACKEND_NONE && disk_stats_bay_layout() != BAY_LAYOUT_NONE;
}

void leds_set_identify_secs(int secs) { identify_secs = secs; }
int  leds_identify_secs(void)         { return identify_secs; }

/* One LED as the CLI reports it:
 * "disk1: status = on, brightness = 64, color = RGB(255, 0, 0)". */
typedef struct { int on, brightness, r, g, b; } led_state_t;

static int cli_read_led(const char *led, led_state_t *st)
{
    char cmd[640], line[128], mode[16];
    snprintf(cmd, sizeof(cmd), "UGREEN_MODEL=idx6011 '%s' %s -status 2>/dev/null",
             cli_path, led);
    FILE *p = popen(cmd, "r");
    if (!p) return -1;
    int got = 0;
    while (got != 5 && fgets(line, sizeof(line), p))
        got = sscanf(line, "%*[^:]: status = %15[^,], brightness = %d, color = RGB(%d, %d, %d)",
                     mode, &st->brightness, &st->r, &st->g, &st->b);
    pclose(p);
    if (got != 5) return -1;
    st->on = strcmp(mode, "off") != 0;
    return 0;
}

int leds_identify(int bay)
{
    if (!leds_can_identify() || bay < 1 || bay > BAY_COUNT) return -1;

    /* Still blinking: the running restore covers this click too, and a second
     * run would read the blue back as the LED's own color. */
    time_t now = time(NULL);
    if (now < identify_until[bay]) return 0;
    identify_until[bay] = now + identify_secs + 2;

    char led[16];
    char cmd[2200];
    int lit = effective();
    fprintf(stderr, "leds: identify bay %d for %d s\n", bay, identify_secs);

    if (backend == BACKEND_SYSFS) {
        /* The module blinks in hardware (blink_type). Afterwards a running
         * diskiomon re-initialises every LED it owns, which restores this one
         * too; with the monitor stopped (LEDs off) the LED goes dark again.
         * Writing 255 first: the module skips a 0 that matches its cache. */
        bay_led_name(bay, 1, led, sizeof(led));
        snprintf(cmd, sizeof(cmd),
                 "(L=/sys/class/leds/%s; echo none > $L/trigger; echo '0 0 255' > $L/color; "
                 "echo 255 > $L/brightness; echo 'blink 150 150' > $L/blink_type; sleep %d; "
                 "echo none > $L/blink_type; "
                 "if systemctl is-active -q ugreen-diskiomon.service; "
                 "then systemctl restart ugreen-diskiomon.service; "
                 "else echo 255 > $L/brightness; echo 0 > $L/brightness; fi) >/dev/null 2>&1 &",
                 led, identify_secs);
    } else {
        /* The static install's monitor knows the bay map and puts the LED
         * back in its idle color itself; without it the install's start
         * script re-applies everything. A bare CLI has neither, so its LED
         * is read first and written back afterwards, color and brightness
         * too: the next "all -on" would light it blue otherwise. An LED
         * that is off reads as brightness 0, which is left out so it cannot
         * replace what the next "on" uses. If that read fails, off still
         * beats blinking on forever. */
        char dir[512], mon[600];
        snprintf(dir, sizeof(dir), "%s", static_script);
        char *slash = strrchr(dir, '/');
        if (slash) *slash = '\0';
        snprintf(mon, sizeof(mon), "%s/ugreen-leds-mon.sh", dir);
        bay_led_name(bay, 0, led, sizeof(led));
        int have_mon = path_exists(mon);
        int bare = !have_mon && !path_exists(static_script);
        led_state_t st;
        char after[800], bright[24] = "";
        if (bare && cli_read_led(led, &st) == 0) {
            if (st.brightness > 0)
                snprintf(bright, sizeof(bright), "-brightness %d ", st.brightness);
            snprintf(after, sizeof(after),
                     "UGREEN_MODEL=idx6011 '%s' %s -color %d %d %d %s%s",
                     cli_path, led, st.r, st.g, st.b, bright,
                     lit && st.on ? "-on" : "-off");
        } else if (!lit || bare)
            snprintf(after, sizeof(after), "UGREEN_MODEL=idx6011 '%s' %s -off", cli_path, led);
        else if (!have_mon)
            snprintf(after, sizeof(after), "sh '%s'", static_script);
        else
            snprintf(after, sizeof(after), ":");
        /* -blink switches the LED off first, which drops its brightness to
         * the MCU's own blink default, so full brightness has to come after it. */
        if (have_mon)
            snprintf(cmd, sizeof(cmd),
                     "(UGREEN_IDENTIFY_SECS=%d sh '%s' --identify %d; %s) >/dev/null 2>&1 &",
                     identify_secs, mon, bay, after);
        else
            snprintf(cmd, sizeof(cmd),
                     "(UGREEN_MODEL=idx6011 '%s' %s -color 0 0 255 -blink 150 150 -brightness 255; "
                     "sleep %d; %s) >/dev/null 2>&1 &", cli_path, led, identify_secs, after);
    }
    run(cmd);
    return 0;
}

int leds_init(const char *night_start, const char *night_end)
{
    start_min = parse_hhmm(night_start, 21 * 60);
    end_min = parse_hhmm(night_end, 8 * 60);
    snprintf(window_str, sizeof(window_str), "%02d:%02d-%02d:%02d",
             start_min / 60, start_min % 60, end_min / 60, end_min % 60);
    backend = detect_backend();
    if (backend == BACKEND_CLI)
        fprintf(stderr, "leds: cli %s, start script %s\n", cli_path,
                path_exists(static_script) ? static_script : "(none)");
    return backend != BACKEND_NONE;
}

void leds_startup(int on, int night_enabled)
{
    user_on = !!on;
    night_on = !!night_enabled;
    night_override = 0;
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    night_active_now = in_window(&tm);
    apply(effective());
}

int leds_user_on(void)       { return user_on; }
int leds_night_enabled(void) { return night_on; }
int leds_effective_on(void)  { return effective(); }
const char *leds_night_window(void) { return window_str; }
const char *leds_night_label(void)  { return start_min == end_min ? "24 h" : window_str; }

void leds_toggle(void)
{
    if (effective()) {
        /* turning off: an active override just ends; otherwise it is intent */
        if (night_on && night_active_now && night_override)
            night_override = 0;
        else
            user_on = 0;
    } else {
        user_on = 1;
        if (night_on && night_active_now)
            night_override = 1; /* stay on until the window ends */
    }
    apply(effective());
}

void leds_set_night(int enabled)
{
    night_on = !!enabled;
    night_override = 0;
    apply(effective());
}

void leds_set_window(const char *start, const char *end)
{
    start_min = parse_hhmm(start, start_min);
    end_min = parse_hhmm(end, end_min);
    snprintf(window_str, sizeof(window_str), "%02d:%02d-%02d:%02d",
             start_min / 60, start_min % 60, end_min / 60, end_min % 60);
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    night_active_now = in_window(&tm);
    night_override = 0;
    apply(effective());
}

int leds_tick(time_t now)
{
    static time_t last = 0;
    if (now == last) return 0;
    last = now;

    /* Late backend: the kernel module / CLI can appear after daemon start
     * (boot ordering, or the user just ran setup-ugreen-leds.sh). */
    if (backend != BACKEND_SYSFS) {
        int nb = detect_backend();
        if (nb != backend && nb != BACKEND_NONE) {
            backend = nb;
            applied_state = -1; /* force re-apply through the new backend */
        }
    }
    if (backend == BACKEND_NONE) return 0;

    /* Drift check: at boot the LED services can start after the daemon and
     * re-light everything although the remembered state is "off" (and the
     * pre-registration sysfs writes were no-ops). The power LED brightness
     * mirrors our on/off writes, so a mismatch means someone else won. */
    if (backend == BACKEND_SYSFS && applied_state >= 0) {
        int hw = sysfs_read_int("power", "brightness");
        if (hw >= 0 && (hw > 0) != applied_state)
            applied_state = -1; /* force re-apply below */
    }

    struct tm tm;
    localtime_r(&now, &tm);
    int active = in_window(&tm);
    if (active != night_active_now) {
        night_active_now = active;
        if (!active) night_override = 0; /* an override lasts one window */
    }

    int want = effective();
    if (want != applied_state) {
        apply(want);
        return 1;
    }
    return 0;
}
