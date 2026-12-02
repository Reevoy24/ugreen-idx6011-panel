/* Tests for the stalled-fan detection (include/fan_stall.h), no hardware needed.
 *   gcc -Wall -Wextra -Iinclude -o /tmp/fan_stall_check test/fan_stall_check.c && /tmp/fan_stall_check
 * Simulates ug-fand's loop at a 3 s interval. */
#include <stdio.h>
#include <string.h>
#include "fan_stall.h"

static int fails;
#define CHECK(cond, ...) do { if (!(cond)) { fails++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

/* run n cycles of 3 s with the same readings; returns the last mask */
static int run(fan_stall_t *st, int n, long r0, long r1, long r2, long r3, int pct, int *flips)
{
    long rpm[4] = { r0, r1, r2, r3 };
    int p[4] = { pct, pct, pct, pct };
    int mask = 0, f, all = 0;
    for (int i = 0; i < n; i++) { mask = fan_stall_update(st, rpm, p, 3, &f); all |= f; }
    if (flips) *flips = all;
    return mask;
}

int main(void)
{
    fan_stall_t st;
    int flips;

    /* healthy fans never trip, at any speed */
    memset(&st, 0, sizeof(st));
    CHECK(run(&st, 100, 600, 610, 800, 790, 15, &flips) == 0 && flips == 0, "healthy fans at 15%% flagged");
    CHECK(run(&st, 100, 2400, 2300, 2200, 2100, 100, NULL) == 0, "healthy fans at 100%% flagged");

    /* a fan below its start threshold at a low curve floor is not a failure */
    memset(&st, 0, sizeof(st));
    CHECK(run(&st, 100, 0, 600, 800, 800, 12, NULL) == 0, "cpufan1 at 0 rpm / 12%% flagged");
    CHECK(run(&st, 100, 0, 600, 800, 800, STALL_MIN_PCT - 1, NULL) == 0, "0 rpm just under the gate flagged");

    /* a dead fan at a judged speed trips after STALL_SECS, not before */
    memset(&st, 0, sizeof(st));
    CHECK(run(&st, 4, 800, 800, 0, 800, 30, NULL) == 0, "tripped after 12 s (< STALL_SECS)");
    CHECK(run(&st, 1, 800, 800, 0, 800, 30, &flips) == (1 << 2) && flips == (1 << 2),
          "sysfan1 not flagged after 15 s at 0 rpm / 30%%");
    CHECK(run(&st, 10, 800, 800, 0, 800, 100, &flips) == (1 << 2) && flips == 0, "stall cleared or re-flipped while dead");

    /* recovery needs RECOVER_READS good readings in a row */
    CHECK(run(&st, 1, 800, 800, 900, 800, 100, NULL) == (1 << 2), "recovered after one good reading");
    CHECK(run(&st, 1, 800, 800, 0, 800, 100, NULL) == (1 << 2), "dropped flag on a bad reading");
    CHECK(run(&st, 1, 800, 800, 900, 800, 100, NULL) == (1 << 2), "good-reading count not reset by the bad one");
    CHECK(run(&st, 1, 800, 800, 900, 800, 100, &flips) == 0 && flips == (1 << 2), "not recovered after two good readings");

    /* a brief 0 (EC hiccup) is ignored, and a good reading resets the clock */
    memset(&st, 0, sizeof(st));
    run(&st, 4, 0, 800, 800, 800, 40, NULL);
    run(&st, 1, 800, 800, 800, 800, 40, NULL);
    CHECK(run(&st, 4, 0, 800, 800, 800, 40, NULL) == 0, "bad time not reset by a good reading");

    /* dropping below the gate stops the clock (fan slowed to a stop at a low floor) */
    memset(&st, 0, sizeof(st));
    run(&st, 4, 800, 0, 800, 800, 40, NULL);
    run(&st, 1, 800, 0, 800, 800, 10, NULL);
    CHECK(run(&st, 4, 800, 0, 800, 800, 40, NULL) == 0, "bad time kept across a low-duty reading");

    /* missing fans (-1: non-Pro has no CPU fans) and failed reads change nothing */
    memset(&st, 0, sizeof(st));
    CHECK(run(&st, 100, -1, -1, 800, 800, 50, NULL) == 0, "absent fans flagged");
    run(&st, 6, 800, 800, 0, 800, 50, NULL);                   /* sysfan1 stalls */
    CHECK(run(&st, 10, 800, 800, -1, 800, 100, NULL) == (1 << 2), "a failed read cleared the stall");

    /* unknown duty (first cycle, pct -1) is never judged */
    memset(&st, 0, sizeof(st));
    CHECK(run(&st, 100, 0, 0, 0, 0, -1, NULL) == 0, "fans judged with unknown duty");

    /* two fans at once */
    memset(&st, 0, sizeof(st));
    CHECK(run(&st, 5, 0, 800, 800, 0, 60, NULL) == ((1 << 0) | (1 << 3)), "two stalled fans not both flagged");

    if (fails) { printf("%d check(s) failed\n", fails); return 1; }
    printf("fan_stall: all checks passed\n");
    return 0;
}
