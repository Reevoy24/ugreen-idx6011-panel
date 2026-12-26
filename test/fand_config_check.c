/* Setting one key in ug-fand's config must keep everything else — no root:
 *
 *   gcc -Iinclude test/fand_config_check.c -o fand-config-check && ./fand-config-check
 *
 * Runs against the config we ship: it once outgrew the writer's 64-line
 * buffer, and every mode change cut the fan curves off. */
#include "fand_config.h"

static int fails;
static void expect(const char *what, int ok) {
    if (!ok) { printf("  FAIL %s\n", what); fails++; }
}

static char *slurp(const char *p) {
    static char buf[4][65536];
    static int k;
    char *b = buf[k++ % 4];
    FILE *f = fopen(p, "r");
    size_t n = f ? fread(b, 1, 65535, f) : 0;
    if (f) fclose(f);
    b[n] = '\0';
    return b;
}
static void put(const char *p, const char *s) {
    FILE *f = fopen(p, "w");
    if (!f) { perror(p); exit(1); }
    fputs(s, f);
    fclose(f);
}

int main(void) {
    char dir[] = "/tmp/fand-config-XXXXXX", cfg[64], per[64], want[65536];
    if (!mkdtemp(dir)) return 1;
    snprintf(cfg, sizeof(cfg), "%s/config", dir);
    snprintf(per, sizeof(per), "%s/persist", dir);
    printf("fan config writer:\n");

    /* the shipped config: only the mode line may change */
    char *orig = slurp("packaging/fand/config.example");
    expect("shipped config found (run from the repo root)", *orig != '\0');
    put(cfg, orig);
    chmod(cfg, 0600);
    expect("set mode", fand_config_update(cfg, per, "mode", "silent") == 0);
    char *m = strstr(orig, "\nmode=default");
    expect("shipped config has a mode line", m != NULL);
    if (m) {
        snprintf(want, sizeof(want), "%.*s\nmode=silent%s", (int)(m - orig), orig,
                 m + strlen("\nmode=default"));
        expect("everything but mode unchanged", strcmp(slurp(cfg), want) == 0);
        expect("persistent copy identical", strcmp(slurp(per), want) == 0);
    }
    struct stat st;
    expect("permissions kept", stat(cfg, &st) == 0 && (st.st_mode & 0777) == 0600);

    /* a key far down is replaced, not appended */
    expect("set curve", fand_config_update(cfg, NULL, "sys_turbo", "0:50,60:100") == 0);
    char *c = strstr(slurp(cfg), "\nsys_turbo=0:50,60:100\n");
    expect("curve replaced once", c && !strstr(c + 1, "\nsys_turbo="));

    /* spacing, comments, similar names, long lines, no newline at the end */
    char big[1200];
    memset(big, 'x', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    snprintf(want, sizeof(want), "#mode=a\n mode = b\nmode_x=c\n#%s\nlast=1", big);
    put(cfg, want);
    fand_config_update(cfg, NULL, "mode", "turbo");
    fand_config_update(cfg, NULL, "new", "2");
    snprintf(want, sizeof(want), "#mode=a\nmode=turbo\nmode_x=c\n#%s\nlast=1\nnew=2\n", big);
    expect("mixed file", strcmp(slurp(cfg), want) == 0);

    /* no file yet, and one that cannot be read as a file */
    unlink(cfg);
    expect("missing file is created", fand_config_update(cfg, NULL, "mode", "silent") == 0 &&
                                      strcmp(slurp(cfg), "mode=silent\n") == 0);
    expect("unreadable path is an error", fand_config_update(dir, NULL, "mode", "x") == -1);
    expect("failed mirror is reported", fand_config_update(cfg, "/nonexistent/x", "mode", "turbo") == 1);

    unlink(cfg); unlink(per); rmdir(dir);
    printf(fails ? "  %d FAILED\n" : "  ok\n", fails);
    return fails != 0;
}
