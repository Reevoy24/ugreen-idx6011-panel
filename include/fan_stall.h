#ifndef FAN_STALL_H
#define FAN_STALL_H

/* Stalled-fan detection for ug-fand. Header-only so ug-fand needs no extra
 * build input and test/fan_stall_check.c can drive it without hardware.
 *
 * A fan counts as stalled when it reads under STALL_RPM for STALL_SECS while
 * it was driven at STALL_MIN_PCT or more. Two things keep a healthy fan from
 * ever tripping it:
 *   - the speed gate: at low duty a fan that stands still is not broken. Some
 *     fans need ~14-15% to start (cpufan1 on the maintainer's unit stalls at
 *     12%), so a curve floor below that may legitimately read 0 rpm.
 *   - the time gate: the tach may read 0 for a moment (EC hiccup, a fan
 *     spinning up after the duty rose from a stalled low floor).
 * The duty that counts is the one the fan has had since the previous reading,
 * not the one written this cycle: a tach read right after a write still shows
 * the old speed.
 *
 * A stalled fan recovers after RECOVER_READS readings at or above STALL_RPM in
 * a row. ug-fand drives the stalled fan's zone at 100% meanwhile, which is also
 * the best chance to restart it. */

#define FAN_STALL_N     4      /* cpufan1, cpufan2, sysfan1, sysfan2 */
#define STALL_MIN_PCT   20     /* only judge a fan driven at least this hard */
#define STALL_RPM       100    /* below this a fan counts as standing still */
#define STALL_SECS      15     /* this long in a row before it is called stalled */
#define RECOVER_READS   2      /* good readings in a row to call it running again */

typedef struct {
    int bad_secs[FAN_STALL_N];
    int good_reads[FAN_STALL_N];
    int stalled[FAN_STALL_N];
} fan_stall_t;

/* rpm[i]: this cycle's tach reading, <0 = no such fan or a failed read (left
 * as it is). pct[i]: duty the fan had since the previous reading, <0 = unknown
 * (first cycle). dt: seconds since the previous call. Returns the bitmask of
 * stalled fans (bit i = fan i); *changed gets the bits that flipped. */
static inline int fan_stall_update(fan_stall_t *st, const long rpm[FAN_STALL_N],
                                   const int pct[FAN_STALL_N], int dt, int *changed)
{
    int mask = 0, flip = 0;
    for (int i = 0; i < FAN_STALL_N; i++) {
        int was = st->stalled[i];
        if (rpm[i] >= 0) {
            int still = rpm[i] < STALL_RPM;
            if (st->stalled[i]) {
                st->good_reads[i] = still ? 0 : st->good_reads[i] + 1;
                if (st->good_reads[i] >= RECOVER_READS) {
                    st->stalled[i] = 0;
                    st->bad_secs[i] = 0;
                }
            } else if (still && pct[i] >= STALL_MIN_PCT) {
                st->bad_secs[i] += dt;
                if (st->bad_secs[i] >= STALL_SECS) {
                    st->stalled[i] = 1;
                    st->good_reads[i] = 0;
                }
            } else {
                st->bad_secs[i] = 0;
            }
        }
        if (st->stalled[i]) mask |= 1 << i;
        if (st->stalled[i] != was) flip |= 1 << i;
    }
    if (changed) *changed = flip;
    return mask;
}

#endif
