/* ug-fand --supervise: when is the daemon started again, and does a stop end
 * it? The real supervise() with stand-in daemons, no hardware needed. */
#define main ug_fand_main
#include "../src/ug_fand.c"
#undef main
#include <sys/mman.h>

static int fails;
static volatile int *starts;    /* shared: how often a child was started */

static void expect(const char *what, int ok) {
    if (!ok) { fails++; printf("  FAIL: %s (starts=%d)\n", what, *starts); }
}

/* Runs a supervisor whose daemon behaves as `daemon` says; sends it `sig`
 * after `after` ms. Returns the supervisor's exit code, or -1. */
static int run(void (*daemon)(int nth), int sig, int after) {
    *starts = 0;
    fflush(stdout);
    pid_t p = fork();
    if (p == 0) {
        int rc = supervise();
        if (rc < 0) { daemon(++*starts); _exit(99); }
        _exit(rc);
    }
    if (sig) { usleep((useconds_t)after * 1000); kill(p, sig); }
    int st = -1;
    waitpid(p, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static void dies_once(int nth)   { if (nth == 1) raise(SIGKILL); _exit(0); }
static void segfaults(int nth)   { if (nth == 1) { signal(SIGSEGV, SIG_DFL); raise(SIGSEGV); } _exit(0); }
static void unsupported(int nth) { (void)nth; _exit(2); }
static void busy(int nth)        { (void)nth; _exit(1); }
static void always_dies(int nth) { (void)nth; raise(SIGKILL); }
static void runs(int nth) {      /* the daemon's own signal handling */
    (void)nth;
    struct sigaction sa = { .sa_handler = on_signal };
    sigaction(SIGTERM, &sa, NULL);
    while (running) usleep(20000);
    _exit(0);
}

int main(void) {
    starts = mmap(NULL, sizeof(int), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    printf("ug-fand supervisor:\n");
    expect("killed daemon is started again", run(dies_once, 0, 0) == 0 && *starts == 2);
    expect("crashed daemon is started again", run(segfaults, 0, 0) == 0 && *starts == 2);
    expect("wrong hardware is final", run(unsupported, 0, 0) == 2 && *starts == 1);
    expect("a second instance is final", run(busy, 0, 0) == 1 && *starts == 1);
    expect("stop ends the daemon", run(runs, SIGTERM, 300) == 0 && *starts == 1);
    expect("stop while waiting to restart", run(always_dies, SIGTERM, 500) == 0 && *starts == 1);
    printf(fails ? "  %d FAILED\n" : "  ok\n", fails);
    return fails != 0;
}
