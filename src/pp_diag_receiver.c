/* pp_diag_receiver.c — DIAGNOSTIC: measure cross-core Prime+Probe on data set 0.
 *
 * Repeatedly PRIME set 0 then PROBE it, and report the probe-time distribution
 * plus the fraction that look "evicted" (slow). No handshake.
 *
 * Run it TWICE:
 *   (A) ALONE                         -> baseline: nobody evicts set 0, so the
 *                                        probe should almost always be FAST
 *                                        (~0% slow). Confirms priming holds.
 *   (B) WITH pp_diag_sender running   -> if cross-core Prime+Probe works, the
 *                                        sender on core 1 evicts set 0 and a
 *                                        large fraction of probes go SLOW.
 *
 * A clear gap between (A) and (B) proves the primitive. If (B) looks like (A),
 * cross-core Prime+Probe detection is too weak and we must strengthen eviction.
 *
 *   gcc -O2 pp_diag_receiver.c -o pp_diag_receiver && ./pp_diag_receiver
 */
#include "pp_common.h"
#define M 20000
int main(void){
    pin(CORE_RX);
    if(pp_init()) return 1;
    uint64_t thr = self_calibrate(SET_CAL);

    static uint64_t v[M];
    for(int i=0;i<M;i++){ prime_set(0); v[i]=probe_set(0); }

    qsort(v,M,sizeof v[0],cmp_u64);
    int slow=0; for(int i=0;i<M;i++) if(v[i]>=thr) slow++;
    printf("probe set 0 over %d samples: p10=%llu  median=%llu  p90=%llu  max=%llu\n",
        M,(unsigned long long)v[M/10],(unsigned long long)v[M/2],
        (unsigned long long)v[9*M/10],(unsigned long long)v[M-1]);
    printf(">= threshold(%llu) i.e. looks EVICTED: %.1f%%\n",
        (unsigned long long)thr, 100.0*slow/M);
    return 0;
}
