/*
 * ug-fand — fan monitor + control daemon for the UGREEN iDX6011 (Pro + non-Pro).
 *
 * Talks to the ITE IT55xx embedded controller as a standard ACPI EC
 * (ports 0x62 data / 0x66 cmd+status) — the SAME EC the panel uses for the
 * backlight. The non-Pro iDX6011 uses the same EC and protocol but only
 * 2 system fans at different offsets (auto-detected by DMI; see REG_NP_* below).
 * Reverse-engineered from UGOS' ug_idx6011pro-sio.ko / ug_idx6011-sio.ko:
 *
 *   Fan tach (RPM, read, 16-bit big-endian):
 *     cpufan1 EC[0x34:0x35]  cpufan2 EC[0x36:0x37]
 *     sysfan1 EC[0x38:0x39]  sysfan2 EC[0x3A:0x3B]
 *   Fan duty (write; per fan: enable byte = 1, then raw duty 0..198):
 *     cpufan1 EC[0xB0]=1,[0xB1]=duty  cpufan2 EC[0xB2]=1,[0xB3]=duty
 *     sysfan1 EC[0xB4]=1,[0xB5]=duty  sysfan2 EC[0xB6]=1,[0xB7]=duty
 *
 * Fan speed is handled everywhere in this daemon as a PERCENT (0-100): the
 * config curves, the deadband and the status file are all 0-100%. The raw EC
 * register only takes 0..198 (0xC6 = full), so percent is scaled to raw at the
 * moment of writing — that's the only place 198 appears. 100% = full speed.
 *
 * Runs on Proxmox / TrueNAS / Debian (anywhere with /dev port I/O as root).
 * NOT for UGOS — there the proprietary driver owns the EC and would fight us.
 * Needs root (port I/O via ioperm).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <sys/io.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <pthread.h>
#include "version.h"
#include "fand_api.h"     /* optional web dashboard (pulls in the stat collectors) */
#include "snmp.h"         /* drive temps from a VM's SNMP agent (disk_temp_snmp) */
#include "fan_stall.h"    /* stalled-fan detection */
#include "fand_config.h"  /* writing one key back to the config */

/* ---- EC interface ---- */
#define EC_SC   0x66          /* command / status port */
#define EC_DATA 0x62          /* data port             */
#define EC_IBF  0x02          /* input buffer full     */
#define EC_OBF  0x01          /* output buffer full    */
#define EC_CMD_READ  0x80     /* read EC memory byte   */
#define EC_CMD_WRITE 0x81     /* write EC memory byte  */

/* Fan registers — iDX6011 *Pro* (4 fans: cpufan1/2, sysfan1/2) */
#define REG_CPUFAN1_RPM 0x34  /* hi,lo at 0x34/0x35 */
#define REG_CPUFAN2_RPM 0x36
#define REG_SYSFAN1_RPM 0x38
#define REG_SYSFAN2_RPM 0x3A
#define REG_CPU_EN1  0xB0     /* enable=1, duty, enable=1, duty */
#define REG_SYS_EN1  0xB4

/* Fan registers — iDX6011 *non-Pro*. SAME IT55xx EC and 0..198 scale,
 * but only 2 system fans and different offsets. Reverse-engineered from UGOS
 * ug_idx6011-sio.ko (set_sys_fan/fan_read) and confirmed against a live EC dump:
 *   tach (hi,lo): sysfan1 0x96/0x97, sysfan2 0x98/0x99
 *   duty (enable=1,duty x2):       0x9C/0x9D (sysfan1), 0x9E/0x9F (sysfan2) */
#define REG_NP_SYSFAN1_RPM 0x96
#define REG_NP_SYSFAN2_RPM 0x98
#define REG_NP_SYS_EN1     0x9C  /* writes 0x9C..0x9F = both system fans */

/* fan names as the status file, the API and the logs use them (= rpm[] order) */
static const char *const fan_name[FAN_STALL_N] = { "cpufan1", "cpufan2", "sysfan1", "sysfan2" };

#define EC_DUTY_MAX  198      /* raw EC duty register max (0xC6) = 100% fan */
#define SPEED_FULL   100      /* fan speed is a percent 0..100 */
#define SPEED_DEADBAND 3      /* % — hold steady for smaller changes (anti-hunt) */

/* Critical temperatures (deg C) that force fans to full regardless of mode.
 * SYS_CRIT is set for spinning HDDs, which run warm (60C is reached fast in
 * summer); the curve already ramps hard well before this last-resort failsafe.
 * These are the DEFAULTS — overridable via cpu_crit= / sys_crit= in the config
 * (some NVMe drives legitimately idle warmer than any HDD should ever get). */
#define CPU_CRIT 88
#define SYS_CRIT 68

/* Shared with ug-paneld's backlight: serialize EC transactions */
#define EC_LOCK_PATH   "/run/ug-ec.lock"
#define CONFIG_PATH    "/etc/ug-fand/config"
#define STATUS_DIR     "/run/ug-fand"
#define STATUS_PATH    "/run/ug-fand/status"
#define INSTANCE_LOCK  "/run/ug-fand/lock"
/* A restart may overlap: the old daemon first finishes its SNMP poll and its
 * last web request. Giving up too early would leave no daemon at all. */
#define INSTANCE_WAIT_SECS 20

static volatile sig_atomic_t running = 1;
static int lock_fd = -1;
static int g_nonpro = 0;   /* iDX6011 non-Pro: 2 sys fans on the IT55xx EC at 0x96/0x9C */

/* ---- low level EC ---- */
static void ec_lock(void)   { if (lock_fd >= 0) flock(lock_fd, LOCK_EX); }
static void ec_unlock(void) { if (lock_fd >= 0) flock(lock_fd, LOCK_UN); }

static int ec_wait(int mask, int want) {
    for (int i = 0; i < 10000; i++) {
        int s = inb(EC_SC);
        if (((s & mask) != 0) == (want != 0)) return 0;
        struct timespec ts = { .tv_nsec = 50000 }; /* 50us */
        nanosleep(&ts, NULL);
    }
    return -1;
}

static int ec_read(uint8_t addr, uint8_t *out) {
    int rc = -1;
    ec_lock();
    if (ec_wait(EC_IBF, 0)) goto done;
    outb(EC_CMD_READ, EC_SC);
    if (ec_wait(EC_IBF, 0)) goto done;
    outb(addr, EC_DATA);
    if (ec_wait(EC_OBF, 1)) goto done;
    *out = inb(EC_DATA);
    rc = 0;
done:
    ec_unlock();
    return rc;
}

static int ec_write(uint8_t addr, uint8_t val) {
    int rc = -1;
    ec_lock();
    if (ec_wait(EC_IBF, 0)) goto done;
    outb(EC_CMD_WRITE, EC_SC);
    if (ec_wait(EC_IBF, 0)) goto done;
    outb(addr, EC_DATA);
    if (ec_wait(EC_IBF, 0)) goto done;
    outb(val, EC_DATA);
    rc = 0;
done:
    ec_unlock();
    return rc;
}

static long fan_rpm(uint8_t reg) {
    uint8_t hi, lo;
    if (ec_read(reg, &hi) || ec_read(reg + 1, &lo)) return -1;
    return ((long)hi << 8) | lo;
}

/* set a fan pair from a speed PERCENT (0..100); scaled to the raw EC range */
static void set_fan_pair(uint8_t base, int pct) {
    if (pct < 0) pct = 0; else if (pct > SPEED_FULL) pct = SPEED_FULL;
    int raw = pct * EC_DUTY_MAX / SPEED_FULL;   /* 0..100% -> EC 0..198 */
    ec_write(base,     1);
    ec_write(base + 1, (uint8_t)raw);
    ec_write(base + 2, 1);
    ec_write(base + 3, (uint8_t)raw);
}

/* ---- temperatures (hwmon) ---- */
static int read_sysfs_int(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    long v = -1;
    if (fscanf(f, "%ld", &v) != 1) v = -1;
    fclose(f);
    return (int)v;
}

/* Hottest reading across all matching hwmon devices, scanning temp1..temp<nsen>
 * per device. nsen limits the per-device scan: the NVMe driver exposes the
 * Composite value (the one the drive's own warning/critical thresholds are
 * specified against) as temp1 and vendor-specific extra sensors as temp2+ —
 * e.g. Phison controllers report a die sensor that sits at ~75C near-idle,
 * which used to trip the disk-critical failsafe permanently (issue #7). */
static int hwmon_temp_max_n(const char *want, int nsen) {
    int best = -1;
    DIR *d = opendir("/sys/class/hwmon");
    if (!d) return -1;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "hwmon", 5) != 0) continue;
        char p[512], name[64] = "";
        snprintf(p, sizeof(p), "/sys/class/hwmon/%s/name", e->d_name);
        FILE *nf = fopen(p, "r");
        if (nf) { if (fscanf(nf, "%63s", name) != 1) name[0] = 0; fclose(nf); }
        if (!strstr(name, want)) continue;
        for (int i = 1; i <= nsen; i++) {
            snprintf(p, sizeof(p), "/sys/class/hwmon/%s/temp%d_input", e->d_name, i);
            int mC = read_sysfs_int(p);
            if (mC > 0 && mC / 1000 > best) best = mC / 1000;
        }
    }
    closedir(d);
    return best;
}

static int hwmon_temp_max(const char *want) { return hwmon_temp_max_n(want, 24); }

static int cpu_temp(void) {
    int t = hwmon_temp_max("coretemp");
    if (t < 0) t = hwmon_temp_max("k10temp");   /* AMD */
    if (t < 0) t = hwmon_temp_max("acpitz");
    return t;
}

/* Unraid reports every drive spun down: no cooling demand — distinct from -1
 * (no reading at all), which trips the missing-sensor failsafe. */
#define TEMP_ASLEEP (-2)
/* A configured external source went missing or stale. The drives it watches are
 * exactly the ones no local sensor can see, so this is a LOST sensor, not a cool
 * one: it has to trip the failsafe instead of quietly falling back to the NVMe
 * reading it was configured to replace. */
#define TEMP_STALE  (-3)

/* Hottest spinning drive, from the first source that is configured/present:
 *   1. an external file (disk_temp_file) — for drives this host cannot see at
 *      all, e.g. a pool whose HBA is passed through to a VM. Configured means
 *      authoritative: those drives are the ones that matter, so a missing or
 *      stale file is a lost sensor (TEMP_STALE), not a reason to fall back.
 *   2. Unraid's emhttpd (disks.ini) — zero disk I/O, spun-down drives stay asleep.
 *   3. the drivetemp hwmon, where EVERY read is a live SMART query that audibly
 *      unparks HDD heads on many drives.
 * Cached for max_age seconds — HDDs have huge thermal mass, polling them at the
 * fan loop rate (3 s) just kept resetting their head-park timers. */
static int sata_temp_cached(int max_age) {
    static time_t last = 0;
    static int cached = -1;
    static int warned_stale = 0;
    time_t now = time(NULL);
    if (last == 0 || now - last >= max_age || now < last) {
        int m, n = disk_stats_external_max(&m);
        if (n != DISK_EXT_OFF) {
            cached = (n == DISK_EXT_STALE) ? TEMP_STALE : (m >= 0 ? m : TEMP_ASLEEP);
            if ((cached == TEMP_STALE) != warned_stale) {
                warned_stale = (cached == TEMP_STALE);
                fprintf(stderr, warned_stale
                    ? "ug-fand: external drive temperatures missing or stale — treating the disks as unmonitored\n"
                    : "ug-fand: external drive temperatures are current again\n");
            }
        } else {
            n = disk_stats_unraid_max(&m);
            if (n > 0) cached = (m >= 0) ? m : TEMP_ASLEEP;
            else       cached = hwmon_temp_max("drivetemp");  /* not Unraid (or nothing listed) */
        }
        last = now;
    }
    return cached;
}

static int sys_temp(int disk_max_age) {
    int d = sata_temp_cached(disk_max_age);
    if (d == TEMP_STALE) return -1;   /* failsafe, even though the NVMe still reads */
    /* NVMe: Composite (temp1) ONLY — vendor secondary sensors run far hotter
     * than the value the manufacturer thresholds refer to (see hwmon_temp_max_n) */
    int t = hwmon_temp_max_n("nvme", 1);
    if (d >= 0 && d > t) t = d;
    if (t >= 0) return t;
    if (d == TEMP_ASLEEP) return TEMP_ASLEEP;
    return hwmon_temp_max("acpitz");
}

/* EMA-smooth a reading so brief CPU spikes don't make the fans ramp up and
 * down. Returns the smoothed whole degrees, or -1 when there is no reading —
 * which the caller turns into the missing-sensor failsafe.
 *
 * A reading that goes away drops its average instead of keeping it. The old
 * code held the last value, so a sensor lost mid-run left the curve computing
 * from a frozen temperature, and the failsafe only ever fired for a sensor that
 * was missing from the start (#10: a rebooting storage VM left the fans at 37%
 * while the pool went unmonitored). The average restarts from the first
 * reading once the sensor is back. */
static int smooth_temp(double *ema, int raw) {
    if (raw >= 0) *ema = *ema < 0 ? raw : *ema + (raw - *ema) * 0.2;
    else          *ema = -1;
    return *ema < 0 ? -1 : (int)(*ema + 0.5);
}

/* ---- fan curves (temp -> speed%) ---- */
#define CURVE_MAX 12
typedef struct { int temp; int pct; } point_t;   /* temp in C, fan speed in % */
typedef struct { point_t pts[CURVE_MAX]; int n; } curve_t;

typedef enum { MODE_SILENT, MODE_DEFAULT, MODE_TURBO, MODE_COUNT } fan_mode_t;
static const char *mode_name(fan_mode_t m) {
    return m == MODE_SILENT ? "silent" : m == MODE_TURBO ? "turbo" : "default";
}

typedef struct {
    fan_mode_t mode;
    int interval;
    int disk_interval;         /* s between drive-temp polls (SMART traffic off-Unraid) */
    int cpu_crit, sys_crit;    /* failsafe temps (C) forcing 100% regardless of curve */
    int force;
    int api_port;              /* >0 enables the web dashboard (opt-in) */
    char api_password[64];     /* "" = fan control open on the LAN */
    char storage_path[256];    /* mountpoint the web Storage widget reports (default "/";
                                  on TrueNAS point at a data pool, e.g. /mnt/tank) */
    char disk_temp_file[256];  /* external drive-temperature source, "" = off (default).
                                  For drives the host cannot see; format and rationale
                                  in disk_stats.h */
    int disk_temp_max_age;     /* s before that file counts as no reading at all */
    char disk_temp_snmp[64];   /* IP of a TrueNAS VM whose SNMP agent reports the
                                  temperatures of its (passed-through) disks; ug-fand
                                  polls it and keeps disk_temp_file current. "" = off */
    char disk_temp_snmp_community[65]; /* SNMPv2c community, default "public" */
    int stall_check;           /* 1 = watch for stalled fans (default), 0 = off */
    int stall_simulate;        /* fan whose tach reads as 0, to try the alarm; -1 = off */
    curve_t cpu[MODE_COUNT];
    curve_t sys[MODE_COUNT];
} fanconf_t;

/* Linear interpolation; table is sorted ascending by temp. Returns speed %. */
static int curve_pct(const curve_t *cv, int temp) {
    const point_t *c = cv->pts; int n = cv->n;
    if (n <= 0) return SPEED_FULL;
    if (temp <= c[0].temp) return c[0].pct;
    if (temp >= c[n-1].temp) return c[n-1].pct;
    for (int i = 1; i < n; i++) {
        if (temp <= c[i].temp) {
            int t0 = c[i-1].temp, t1 = c[i].temp, p0 = c[i-1].pct, p1 = c[i].pct;
            return t1 == t0 ? p1 : p0 + (p1 - p0) * (temp - t0) / (t1 - t0);
        }
    }
    return c[n-1].pct;
}

/* Parse "temp:pct,temp:pct,..." into a curve (clamped + sorted). 0 on success. */
static int parse_curve(const char *s, curve_t *c) {
    int n = 0;
    while (*s && n < CURVE_MAX) {
        while (*s == ' ' || *s == '\t' || *s == ',') s++;
        int t, p, len = 0;
        if (sscanf(s, "%d:%d%n", &t, &p, &len) != 2 || len == 0) break;
        s += len;
        if (t < 0) t = 0; else if (t > 120) t = 120;
        if (p < 0) p = 0; else if (p > SPEED_FULL) p = SPEED_FULL;
        c->pts[n].temp = t; c->pts[n].pct = p; n++;
    }
    if (n < 1) return -1;
    for (int i = 1; i < n; i++) {                 /* insertion sort by temp */
        point_t k = c->pts[i]; int j = i - 1;
        while (j >= 0 && c->pts[j].temp > k.temp) { c->pts[j+1] = c->pts[j]; j--; }
        c->pts[j+1] = k;
    }
    c->n = n;
    return 0;
}

static void set_curve(curve_t *c, const point_t *src, int n) {
    c->n = n;
    for (int i = 0; i < n; i++) c->pts[i] = src[i];
}

/* How long an external drive-temperature file stays trustworthy. Long enough to
 * ride out a helper hiccup, short enough that a dead helper (or a VM that went
 * down mid-scrub) does not leave the fans regulating on a frozen number. */
#define DEFAULT_DISK_TEMP_MAX_AGE 120

/* Built-in defaults in PERCENT (used for any curve the config doesn't set).
 * Tuned on a real iDX6011: quiet stock-like idle floor held flat past typical
 * idle, then ramps to 100% before the critical thresholds. */
static void config_defaults(fanconf_t *cf, int cli_force) {
    cf->mode = MODE_DEFAULT;
    cf->interval = 3;
    cf->disk_interval = 30;
    cf->cpu_crit = CPU_CRIT;
    cf->sys_crit = SYS_CRIT;
    cf->force = cli_force;
    cf->api_port = 0;
    cf->api_password[0] = '\0';
    snprintf(cf->storage_path, sizeof(cf->storage_path), "/");
    cf->disk_temp_file[0] = '\0';
    cf->disk_temp_max_age = DEFAULT_DISK_TEMP_MAX_AGE;
    cf->disk_temp_snmp[0] = '\0';
    snprintf(cf->disk_temp_snmp_community, sizeof(cf->disk_temp_snmp_community), "public");
    cf->stall_check = 1;
    cf->stall_simulate = -1;
    static const point_t cs[] = {{0,14},{64,14},{74,35},{82,71}, {88,100}};
    static const point_t cd[] = {{0,15},{60,15},{70,38},{78,71}, {86,100}};
    static const point_t ct[] = {{0,25},{55,25},{66,66},{75,93}, {82,100}};
    static const point_t ss[] = {{0,20},{54,20},{60,45},{64,75}, {68,100}};
    static const point_t sd[] = {{0,28},{52,28},{58,55},{63,80}, {68,100}};
    static const point_t st[] = {{0,48},{47,48},{51,76},{55,96}, {58,100}};
    set_curve(&cf->cpu[MODE_SILENT], cs, 5);
    set_curve(&cf->cpu[MODE_DEFAULT], cd, 5);
    set_curve(&cf->cpu[MODE_TURBO], ct, 5);
    set_curve(&cf->sys[MODE_SILENT], ss, 5);
    set_curve(&cf->sys[MODE_DEFAULT], sd, 5);
    set_curve(&cf->sys[MODE_TURBO], st, 5);
}

/* Reset to defaults, then apply overrides from the config file. Called at
 * startup and whenever the file changes (so edits hot-reload). */
static void load_config(fanconf_t *cf, int cli_force) {
    config_defaults(cf, cli_force);
    FILE *f = fopen(CONFIG_PATH, "r");
    /* the external source is process-global state inside disk_stats, so it is
     * re-applied on every load — including the no-config-file case */
    if (!f) { disk_stats_set_external(cf->disk_temp_file, cf->disk_temp_max_age); return; }
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char key[64], val[192];
        if (sscanf(line, " %63[^= ] = %191[^\n\r]", key, val) != 2) continue;
        size_t L = strlen(val);
        while (L && (val[L-1] == ' ' || val[L-1] == '\t' || val[L-1] == '\r')) val[--L] = 0;
        if (!strcmp(key, "mode")) {
            if (!strcmp(val, "silent")) cf->mode = MODE_SILENT;
            else if (!strcmp(val, "turbo")) cf->mode = MODE_TURBO;
            else cf->mode = MODE_DEFAULT;
        } else if (!strcmp(key, "interval")) {
            int v = atoi(val); if (v >= 1 && v <= 60) cf->interval = v;
        } else if (!strcmp(key, "disk_interval")) {
            int v = atoi(val); if (v >= 5 && v <= 3600) cf->disk_interval = v;
        } else if (!strcmp(key, "cpu_crit")) {
            int v = atoi(val); if (v >= 40 && v <= 105) cf->cpu_crit = v;
        } else if (!strcmp(key, "sys_crit")) {
            int v = atoi(val); if (v >= 40 && v <= 105) cf->sys_crit = v;
        } else if (!strcmp(key, "force")) {
            cf->force = atoi(val);
        } else if (!strcmp(key, "api_port")) {
            int v = atoi(val); if (v >= 0 && v <= 65535) cf->api_port = v;
        } else if (!strcmp(key, "api_password")) {
            snprintf(cf->api_password, sizeof(cf->api_password), "%s", val);
        } else if (!strcmp(key, "storage_path")) {
            snprintf(cf->storage_path, sizeof(cf->storage_path), "%s", val);
        } else if (!strcmp(key, "disk_temp_file")) {
            snprintf(cf->disk_temp_file, sizeof(cf->disk_temp_file), "%s", val);
        } else if (!strcmp(key, "disk_temp_max_age")) {
            /* 0 = never expire (only for a source that cannot go stale) */
            int v = atoi(val); if (v == 0 || (v >= 10 && v <= 86400)) cf->disk_temp_max_age = v;
        } else if (!strcmp(key, "disk_temp_snmp")) {
            snprintf(cf->disk_temp_snmp, sizeof(cf->disk_temp_snmp), "%.63s", val);   /* an IP: 45 chars max */
        } else if (!strcmp(key, "disk_temp_snmp_community")) {
            snprintf(cf->disk_temp_snmp_community, sizeof(cf->disk_temp_snmp_community), "%.64s", val);   /* SNMP_COMMUNITY_MAX */
        } else if (!strcmp(key, "stall_check")) {
            cf->stall_check = atoi(val) != 0;
        } else if (!strcmp(key, "stall_simulate")) {
            for (int i = 0; i < FAN_STALL_N; i++)
                if (!strcmp(val, fan_name[i])) cf->stall_simulate = i;
        }
        else if (!strcmp(key, "cpu_silent"))  parse_curve(val, &cf->cpu[MODE_SILENT]);
        else if (!strcmp(key, "cpu_default")) parse_curve(val, &cf->cpu[MODE_DEFAULT]);
        else if (!strcmp(key, "cpu_turbo"))   parse_curve(val, &cf->cpu[MODE_TURBO]);
        else if (!strcmp(key, "sys_silent"))  parse_curve(val, &cf->sys[MODE_SILENT]);
        else if (!strcmp(key, "sys_default")) parse_curve(val, &cf->sys[MODE_DEFAULT]);
        else if (!strcmp(key, "sys_turbo"))   parse_curve(val, &cf->sys[MODE_TURBO]);
    }
    fclose(f);
    /* the SNMP poller needs somewhere to put what it reads: the same file every
     * consumer (curve, failsafe, panel, web) already reads */
    if (cf->disk_temp_snmp[0] && !cf->disk_temp_file[0])
        snprintf(cf->disk_temp_file, sizeof(cf->disk_temp_file), "%s", DISK_EXT_DEFAULT_PATH);
    disk_stats_set_external(cf->disk_temp_file, cf->disk_temp_max_age);
}

/* ---- drive temperatures over SNMP (disks behind a passed-through controller) ----
 * With the HBA handed to a TrueNAS VM the host cannot see the pool disks at all.
 * Asking them ourselves (smartctl, drivetemp) is exactly what we must not do:
 * every temperature read is a command to the drive, which can reset its
 * spin-down timer or unpark its heads. TrueNAS already reads each disk every
 * 5 minutes for its own graphs, and its SNMP agent serves those cached values —
 * so polling the agent costs the disks nothing.
 *
 * A successful poll rewrites the external temperature file. A failed one writes
 * nothing, so the file ages past disk_temp_max_age and the missing-sensor
 * failsafe takes over — a dead agent never leaves the fans on a frozen number. */
#define SNMP_POLL_SECS 30

static void snmp_poll(const char *ip, const char *community) {
    static time_t last = 0;
    static int state = -1;                 /* last logged outcome: 1 ok, 0 failing */
    static int last_count = -1;
    static char last_err[160] = "";

    if (!ip[0]) { last = 0; state = -1; last_count = -1; return; }
    time_t now = time(NULL);
    if (last != 0 && now - last < SNMP_POLL_SECS && now >= last) return;
    last = now;

    char text[2048], err[160] = "";
    int n = snmp_truenas_disk_temps(ip, community, text, sizeof(text), err, sizeof(err));
    if (n == 0)
        snprintf(err, sizeof(err), "the agent lists no drive temperatures");
    if (n > 0) {
        int drives;
        if (disk_stats_write_external(text, &drives, err, sizeof(err)) != 0) n = -1;
    }

    /* log state changes only: journal spam every 30 s helps nobody */
    int ok = n > 0;
    if (ok != state || (ok && n != last_count) || (!ok && strcmp(err, last_err) != 0)) {
        if (ok) fprintf(stderr, "ug-fand: SNMP %s: reading %d drive(s)\n", ip, n);
        else    fprintf(stderr, "ug-fand: SNMP %s: %s — drive temperatures will go stale\n", ip, err);
        state = ok;
        last_count = ok ? n : -1;
        snprintf(last_err, sizeof(last_err), "%s", ok ? "" : err);
    }
}

/* cpu_pct / sys_pct in the status file are fan speed in percent (0-100). */
static void fprint_curve(FILE *f, const char *key, const curve_t *c) {
    fprintf(f, "%s=", key);
    for (int i = 0; i < c->n; i++)
        fprintf(f, "%s%d:%d", i ? "," : "", c->pts[i].temp, c->pts[i].pct);
    fputc('\n', f);
}

static void write_status(fan_mode_t mode, int interval, int ct, int st,
                         long c1, long c2, long s1, long s2, int cp, int sp,
                         const curve_t *cpu_c, const curve_t *sys_c,
                         int crit_cpu, int crit_sys, int stalled) {
    char tmp[] = STATUS_PATH ".tmp";
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    /* interval: how often this file is rewritten, so the panel can tell a
     * daemon that died from one that polls slowly */
    fprintf(f, "mode=%s\ninterval=%d\ncpu_temp=%d\nsys_temp=%d\n"
               "cpufan1=%ld\ncpufan2=%ld\nsysfan1=%ld\nsysfan2=%ld\n"
               "cpu_pct=%d\nsys_pct=%d\n"
               "crit_cpu=%d\ncrit_sys=%d\n",
            mode_name(mode), interval, ct, st, c1, c2, s1, s2, cp, sp,
            crit_cpu, crit_sys);
    fprint_curve(f, "cpu_curve", cpu_c);
    fprint_curve(f, "sys_curve", sys_c);
    /* comma list of stalled fans, empty while all of them run */
    fputs("stalled=", f);
    for (int i = 0, first = 1; i < FAN_STALL_N; i++)
        if (stalled & (1 << i)) { fprintf(f, "%s%s", first ? "" : ",", fan_name[i]); first = 0; }
    fputc('\n', f);
    fclose(f);
    rename(tmp, STATUS_PATH);
}

/* Render a curve as "t:p,t:p,..." into buf (for the web snapshot). */
static void curve_to_str(char *buf, size_t sz, const curve_t *c) {
    int off = 0;
    buf[0] = '\0';
    for (int i = 0; i < c->n && (size_t)off < sz; i++)
        off += snprintf(buf + off, sz - (size_t)off, "%s%d:%d",
                        i ? "," : "", c->pts[i].temp, c->pts[i].pct);
}

/* ---- config write-back (for the web dashboard's fan-mode/curve POST) ----
 * Only the web API thread writes the config; the main loop only reads it (and
 * hot-reloads on mtime change). The mutex guards against a (theoretical)
 * concurrent writer. */
int fand_config_set(const char *key, const char *value) {
    static pthread_mutex_t cfg_lock = PTHREAD_MUTEX_INITIALIZER;
    /* TrueNAS/Unraid: /etc is ephemeral and start.sh restores the config from
     * the persistent pool/flash copy on boot, so mirror web edits there too
     * (UG_FAND_PERSIST). Unset on Proxmox (.deb) -> no-op. */
    const char *persist = getenv("UG_FAND_PERSIST");
    pthread_mutex_lock(&cfg_lock);
    int rc = fand_config_update(CONFIG_PATH, persist, key, value);
    pthread_mutex_unlock(&cfg_lock);
    if (rc > 0)
        fprintf(stderr, "ug-fand: cannot mirror config to %s (not reboot-persistent)\n", persist);
    if (rc < 0) fprintf(stderr, "ug-fand: cannot write %s\n", CONFIG_PATH);
    return rc < 0 ? -1 : 0;
}

/* ---- safety ---- */
static int dmi_is_supported(void) {
    char name[128] = "";
    FILE *f = fopen("/sys/class/dmi/id/product_name", "r");
    if (f) { if (!fgets(name, sizeof(name), f)) name[0] = 0; fclose(f); }
    int ok = strstr(name, "iDX6011") != NULL;
    /* Same IT55xx EC family, but the non-Pro keeps its 2 system fans at
     * different EC offsets than the Pro's 4 fans (see REG_NP_* above). */
    g_nonpro = ok && !strstr(name, "Pro");
    return ok;
}

static void on_signal(int s) { (void)s; running = 0; }

/* Only one daemon may drive the fans: two would write different speeds in
 * turn, and the one that exits leaves the 70% failsafe behind. Held for the
 * whole process lifetime; the kernel drops it on any kind of exit. Returns 0
 * when we may run. A lock that cannot be created is no reason not to cool. */
static int instance_lock(const char *path, int wait_secs) {
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) {
        fprintf(stderr, "ug-fand: warning: cannot open %s (%s) — not checking for a second instance\n",
                path, strerror(errno));
        return 0;
    }
    for (int i = 0; running; i++) {
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) return 0;
        if (errno != EWOULDBLOCK && errno != EINTR) return 0;   /* no flock here */
        if (i >= wait_secs) break;
        if (i == 0)
            fprintf(stderr, "ug-fand: another ug-fand is running, waiting up to %d s for it to stop\n",
                    wait_secs);
        sleep(1);
    }
    close(fd);
    return -1;
}

/* --supervise: the start scripts on TrueNAS and Unraid use it, as no service
 * manager restarts the daemon there. Runs the daemon as a child and starts it
 * again when a signal killed it (a crash, the OOM killer). A normal exit is
 * final: it was asked to stop, or it cannot run here. Both processes are called
 * ug-fand, so `pkill -x ug-fand` stops them together.
 * Returns -1 in the child, which goes on as the daemon; in the parent the exit
 * code once the daemon is done for good. */
#define RESTART_DELAY     2    /* s; doubled while it keeps dying within a minute */
#define RESTART_DELAY_MAX 60

static volatile sig_atomic_t sup_child = 0, sup_stop = 0;

static void sup_signal(int s) {
    (void)s;
    sup_stop = 1;
    if (sup_child > 0) kill((pid_t)sup_child, SIGTERM);
}

static int supervise(void) {
    struct sigaction sa = { .sa_handler = sup_signal }, old_term, old_int;
    sigset_t block, old;
    sigemptyset(&block);
    sigaddset(&block, SIGTERM);
    sigaddset(&block, SIGINT);
    sigaction(SIGTERM, &sa, &old_term);
    sigaction(SIGINT, &sa, &old_int);

    int delay = RESTART_DELAY;
    while (!sup_stop) {
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        /* a stop between fork() and storing the pid must still reach the child */
        sigprocmask(SIG_BLOCK, &block, &old);
        pid_t pid = fork();
        if (pid == 0) {
            sigaction(SIGTERM, &old_term, NULL);
            sigaction(SIGINT, &old_int, NULL);
            sigprocmask(SIG_SETMASK, &old, NULL);
            return -1;
        }
        sup_child = pid;
        sigprocmask(SIG_SETMASK, &old, NULL);
        if (pid < 0) {
            fprintf(stderr, "ug-fand: fork failed (%s), running unsupervised\n", strerror(errno));
            sigaction(SIGTERM, &old_term, NULL);
            sigaction(SIGINT, &old_int, NULL);
            return -1;
        }

        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) { }
        sup_child = 0;
        if (WIFEXITED(st)) return WEXITSTATUS(st);
        int sig = WTERMSIG(st);
        if (sup_stop || sig == SIGTERM || sig == SIGINT) return 0;

        clock_gettime(CLOCK_MONOTONIC, &t1);
        if (t1.tv_sec - t0.tv_sec >= 60) delay = RESTART_DELAY;
        fprintf(stderr, "ug-fand: the daemon died (%s), starting it again in %d s\n",
                strsignal(sig), delay);
        for (int i = 0; i < delay && !sup_stop; i++) sleep(1);
        delay = delay * 2 > RESTART_DELAY_MAX ? RESTART_DELAY_MAX : delay * 2;
    }
    return 0;
}

/* Command-line options, answered before the daemon touches the EC. An unknown
 * option is an error rather than ignored: before, `ug-fand --version` silently
 * started a second daemon next to the one already driving the fans.
 * Returns -1 when the daemon should start. */
static int handle_args(int argc, char **argv, int *cli_force, int *cli_supervise) {
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--force")) { *cli_force = 1; continue; }
        if (!strcmp(a, "--supervise")) { *cli_supervise = 1; continue; }
        if (!strcmp(a, "--version")) {
            printf("ug-fand %s\n", UG_FAND_VERSION);
            return 0;
        }
        if (!strcmp(a, "--help") || !strcmp(a, "-h")) {
            puts("Usage: ug-fand [--force] [--supervise] | --version | --help\n"
                 "  --force      run even if DMI does not report an iDX6011\n"
                 "  --supervise  start the daemon again if it crashes (systems without systemd units)\n"
                 "Without options it runs the fan daemon (normally started by its service).");
            return 0;
        }
        fprintf(stderr, "ug-fand: unknown option %s (try --help)\n", a);
        return 2;
    }
    return -1;
}

int main(int argc, char **argv) {
    int cli_force = 0, cli_supervise = 0;
    int rc = handle_args(argc, argv, &cli_force, &cli_supervise);
    if (rc >= 0) return rc;
    if (cli_supervise && (rc = supervise()) >= 0) return rc;

    fanconf_t cf;
    load_config(&cf, cli_force);

    if (!dmi_is_supported() && !cf.force) {
        fprintf(stderr, "ug-fand: this is not a UGREEN iDX6011 (DMI product_name). "
                        "Refusing to poke the EC. Use --force or set force=1 in "
                        CONFIG_PATH " to override.\n");
        return 2;
    }

    if (ioperm(EC_DATA, 1, 1) || ioperm(EC_SC, 1, 1)) {
        fprintf(stderr, "ug-fand: ioperm failed (%s) — must run as root.\n", strerror(errno));
        return 1;
    }

    lock_fd = open(EC_LOCK_PATH, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (lock_fd < 0)
        fprintf(stderr, "ug-fand: warning: cannot open %s (%s) — EC access unserialized\n",
                EC_LOCK_PATH, strerror(errno));

    mkdir(STATUS_DIR, 0755);

    struct sigaction sa = { .sa_handler = on_signal };
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    if (instance_lock(INSTANCE_LOCK, INSTANCE_WAIT_SECS) != 0) {
        if (running) fprintf(stderr, "ug-fand: already running, not starting a second one\n");
        return running ? 1 : 0;
    }

    fprintf(stderr, "ug-fand %s: started, mode=%s, interval=%ds, disk_interval=%ds, model=%s\n",
            UG_FAND_VERSION, mode_name(cf.mode), cf.interval, cf.disk_interval,
            g_nonpro ? "iDX6011 non-Pro (2 sys fans @ 0x9C)" : "iDX6011 Pro (4 fans @ 0xB0)");

    /* Optional web dashboard (opt-in via api_port in the config). Started once
     * here — changing api_port needs a daemon restart (curves/mode hot-reload).
     * web_on gates the per-loop stat collection so the EC-only path stays cheap
     * when no dashboard is configured. */
    int web_on = 0;
    if (cf.api_port > 0)
        web_on = (fand_api_start(cf.api_port, cf.api_password) == 0);

    struct stat cfg_seen;
    memset(&cfg_seen, 0, sizeof(cfg_seen));
    disk_stats_t web_disks;              /* throttled per-drive stats for the web snapshot */
    memset(&web_disks, 0, sizeof(web_disks));
    time_t web_disks_ts = 0;
    double cpu_ema = -1, sys_ema = -1;   /* smoothed temps (kills brief spikes) */
    int applied_cp = -1, applied_sp = -1; /* last applied speed % */
    int warn_cpu_crit = 0, warn_sys_crit = 0, warn_cpu_read = 0, warn_sys_read = 0;
    int cpu_crit_streak = 0, sys_crit_streak = 0;
    fan_stall_t stall;
    memset(&stall, 0, sizeof(stall));
    int stall_mask = 0;                  /* bit i = fan_name[i] is stalled */
    int prev_pct[FAN_STALL_N] = { -1, -1, -1, -1 };   /* duty each fan had until this reading */
    struct timespec last_ts = { 0, 0 };
    while (running) {
        /* hot-reload mode/interval/curves when the config file changes */
        struct stat sb;
        if (stat(CONFIG_PATH, &sb) == 0 && fand_config_changed(&sb, &cfg_seen)) {
            fan_mode_t prev = cf.mode;
            load_config(&cf, cli_force);
            if (cf.mode != prev)
                fprintf(stderr, "ug-fand: mode -> %s\n", mode_name(cf.mode));
            applied_cp = applied_sp = -1;   /* snap to the (possibly new) curves */
        }

        snmp_poll(cf.disk_temp_snmp, cf.disk_temp_snmp_community);   /* no-op unless configured */
        int ct = cpu_temp(), st = sys_temp(cf.disk_interval);

        /* Unraid with every drive spun down: zero cooling demand, not a broken
         * sensor — run the sys curve at its floor (temp 0) and show "no
         * reading", instead of blasting the failsafe over sleeping disks. */
        int st_show = st;
        if (st == TEMP_ASLEEP) { st = 0; st_show = -1; }

        int cts = smooth_temp(&cpu_ema, ct);
        int sts = smooth_temp(&sys_ema, st);

        int cp = cts < 0 ? SPEED_FULL : curve_pct(&cf.cpu[cf.mode], cts);  /* percent */
        int sp = sts < 0 ? SPEED_FULL : curve_pct(&cf.sys[cf.mode], sts);
        /* Critical-temp failsafe on the RAW temp, but debounced: a single cycle
         * over the limit (a brief turbo spike or a one-off bad reading) is
         * ignored; two in a row (~6s) forces full. A missing reading stays
         * instant (handled above via cts/sts < 0). */
        cpu_crit_streak = (ct >= cf.cpu_crit) ? cpu_crit_streak + 1 : 0;
        sys_crit_streak = (st >= cf.sys_crit) ? sys_crit_streak + 1 : 0;
        int cpu_crit = (cpu_crit_streak >= 2), sys_crit = (sys_crit_streak >= 2);
        if (cpu_crit) cp = SPEED_FULL;
        if (sys_crit) sp = SPEED_FULL;

        /* Edge-triggered failsafe logging → journalctl (only on state change, no
         * per-cycle spam): critical-temp trips and missing-sensor fallbacks. */
        int cpu_read = (cts < 0), sys_read = (sts < 0);
        if (cpu_crit != warn_cpu_crit) {
            fprintf(stderr, cpu_crit ? "ug-fand: CPU %dC >= %dC critical — fans forced to 100%%\n"
                                     : "ug-fand: CPU back below critical (now %dC)\n",
                    ct, cf.cpu_crit);
            warn_cpu_crit = cpu_crit;
        }
        if (sys_crit != warn_sys_crit) {
            fprintf(stderr, sys_crit ? "ug-fand: disk %dC >= %dC critical — fans forced to 100%%\n"
                                     : "ug-fand: disk back below critical (now %dC)\n",
                    st, cf.sys_crit);
            warn_sys_crit = sys_crit;
        }
        if (cpu_read != warn_cpu_read) {
            fprintf(stderr, cpu_read ? "ug-fand: no CPU temperature reading — fans forced to 100%% (failsafe)\n"
                                     : "ug-fand: CPU temperature reading restored\n");
            warn_cpu_read = cpu_read;
        }
        if (sys_read != warn_sys_read) {
            fprintf(stderr, sys_read ? "ug-fand: no disk temperature reading — fans forced to 100%% (failsafe)\n"
                                     : "ug-fand: disk temperature reading restored\n");
            warn_sys_read = sys_read;
        }

        /* Deadband: hold the current speed for small target changes (anti-hunt);
         * always honour a jump to full. */
        if (applied_cp < 0 || cp == SPEED_FULL || abs(cp - applied_cp) >= SPEED_DEADBAND)
            applied_cp = cp;
        if (applied_sp < 0 || sp == SPEED_FULL || abs(sp - applied_sp) >= SPEED_DEADBAND)
            applied_sp = sp;

        /* A stalled fan's zone runs at 100%: its twin makes up for it, and full
         * power is the best chance to get it turning again. The deadband state
         * (applied_*) stays on the curve, so the zone drops straight back once
         * the fan runs. */
        int out_cp = (stall_mask & 0x3) ? SPEED_FULL : applied_cp;
        int out_sp = (stall_mask & 0xC) ? SPEED_FULL : applied_sp;

        long rpm[4];        /* cpufan1, cpufan2, sysfan1, sysfan2 (-1 = no such fan) */
        int disp_sp;        /* system-fan speed % actually applied (= np on non-Pro) */
        int cur_pct[FAN_STALL_N];
        if (g_nonpro) {
            /* One fan zone (2 system fans) cools both CPU and disks, so drive it
             * from whichever demand is higher. */
            int np = applied_cp > applied_sp ? applied_cp : applied_sp;
            if (stall_mask & 0xC) np = SPEED_FULL;
            set_fan_pair(REG_NP_SYS_EN1, np);   /* writes 0x9C..0x9F = both fans */
            rpm[0] = -1; rpm[1] = -1;           /* no separate CPU fans on the non-Pro */
            rpm[2] = fan_rpm(REG_NP_SYSFAN1_RPM);
            rpm[3] = fan_rpm(REG_NP_SYSFAN2_RPM);
            disp_sp = np;
            cur_pct[0] = cur_pct[1] = -1;
            cur_pct[2] = cur_pct[3] = np;
        } else {
            set_fan_pair(REG_CPU_EN1, out_cp);
            set_fan_pair(REG_SYS_EN1, out_sp);
            rpm[0] = fan_rpm(REG_CPUFAN1_RPM); rpm[1] = fan_rpm(REG_CPUFAN2_RPM);
            rpm[2] = fan_rpm(REG_SYSFAN1_RPM); rpm[3] = fan_rpm(REG_SYSFAN2_RPM);
            disp_sp = out_sp;
            cur_pct[0] = cur_pct[1] = out_cp;
            cur_pct[2] = cur_pct[3] = out_sp;
        }
        if (cf.stall_simulate >= 0 && rpm[cf.stall_simulate] >= 0)
            rpm[cf.stall_simulate] = 0;

        /* Stalled-fan check. The tach just read still reflects the duty of the
         * previous cycle, so judge it against that (prev_pct). */
        struct timespec now_ts;
        clock_gettime(CLOCK_MONOTONIC, &now_ts);
        int dt = last_ts.tv_sec ? (int)(now_ts.tv_sec - last_ts.tv_sec) : 0;
        last_ts = now_ts;
        int flipped = 0, new_mask = 0;
        if (cf.stall_check) {
            new_mask = fan_stall_update(&stall, rpm, prev_pct, dt, &flipped);
        } else {
            memset(&stall, 0, sizeof(stall));
            flipped = stall_mask;            /* switching the check off clears every alarm */
        }
        for (int i = 0; i < FAN_STALL_N; i++) {
            if (!(flipped & (1 << i))) continue;
            if (new_mask & (1 << i))
                fprintf(stderr, "ug-fand: %s reads %ld rpm at %d%% for %d s — fan stalled? "
                                "%s fans forced to 100%%\n",
                        fan_name[i], rpm[i], prev_pct[i], STALL_SECS,
                        i < 2 ? "CPU" : "system");
            else if (cf.stall_check)
                fprintf(stderr, "ug-fand: %s is turning again (%ld rpm)\n", fan_name[i], rpm[i]);
            else
                fprintf(stderr, "ug-fand: stall check off, %s no longer flagged\n", fan_name[i]);
        }
        stall_mask = new_mask;
        memcpy(prev_pct, cur_pct, sizeof(prev_pct));

        write_status(cf.mode, cf.interval, ct, st_show,
                     g_nonpro ? 0 : rpm[0], g_nonpro ? 0 : rpm[1], rpm[2], rpm[3],
                     g_nonpro ? applied_cp : out_cp, disp_sp,
                     &cf.cpu[cf.mode], &cf.sys[cf.mode], cf.cpu_crit, cf.sys_crit, stall_mask);

        /* Publish a snapshot for the web dashboard: the system/net/disk stats
         * (collected here, in the main thread) plus the fan state we just
         * applied. The API thread only ever reads the published copy. */
        if (web_on) {
            fand_snapshot_t fs;
            memset(&fs, 0, sizeof(fs));
            system_stats_set_root(cf.storage_path);  /* honours storage_path (hot-reloaded) */
            system_stats_collect(&fs.sys);
            net_stats_collect(&fs.net);
            /* per-drive temps on the disk_interval clock, not every cycle —
             * off-Unraid each collect is a SMART query to every drive */
            time_t nowd = time(NULL);
            if (web_disks_ts == 0 || nowd - web_disks_ts >= cf.disk_interval ||
                nowd < web_disks_ts) {
                disk_stats_collect(&web_disks);
                web_disks_ts = nowd;
            }
            fs.disks = web_disks;
            fs.fan_running = 1;
            snprintf(fs.fan_mode, sizeof(fs.fan_mode), "%s", mode_name(cf.mode));
            fs.fan_cpu_temp = ct;
            fs.fan_sys_temp = st_show;
            fs.fan_cpu_pct  = g_nonpro ? applied_cp : out_cp;
            fs.fan_stalled  = stall_mask;
            fs.fan_sys_pct  = disp_sp;
            for (int i = 0; i < 4; i++) fs.fan_rpm[i] = rpm[i];
            curve_to_str(fs.fan_cpu_curve, sizeof(fs.fan_cpu_curve), &cf.cpu[cf.mode]);
            curve_to_str(fs.fan_sys_curve, sizeof(fs.fan_sys_curve), &cf.sys[cf.mode]);
            fs.fan_crit_cpu = cf.cpu_crit;
            fs.fan_crit_sys = cf.sys_crit;
            int sidx;
            snprintf(fs.storage_path, sizeof(fs.storage_path), "%s", cf.storage_path);
            fs.storage_count = system_stats_list_mounts(fs.storage_opts, STORAGE_OPT_MAX,
                                                        cf.storage_path, &sidx);
            fs.valid = 1;
            fand_api_publish(&fs);
        }

        for (int slept = 0; slept < cf.interval && running; slept++) sleep(1);
    }

    if (web_on) fand_api_stop();

    /* failsafe on exit: leave fans at a safe, audible level (70%) */
    if (g_nonpro) {
        set_fan_pair(REG_NP_SYS_EN1, 70);
    } else {
        set_fan_pair(REG_CPU_EN1, 70);
        set_fan_pair(REG_SYS_EN1, 70);
    }
    unlink(STATUS_PATH);   /* nothing updates it any more */
    fprintf(stderr, "ug-fand: stopped (fans set to failsafe 70%%)\n");
    return 0;
}
