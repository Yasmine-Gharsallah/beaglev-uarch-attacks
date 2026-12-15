/* xcore_pp_sender.c — SENDER, cross-core covert channel, Prime+Probe.
 *
 * A fully INDEPENDENT program (no fork, no shared memory with the receiver). It
 * transmits a byte stream purely by evicting shared L2 cache sets, and
 * synchronizes with the receiver through the cache itself (REQ/ACK strobes).
 *
 * Roles of the three cache-set channels (sender's side):
 *   data sets 0..7 : for each 1-bit, EVICT that set (our congruent lines) so the
 *                    receiver's primed lines there get pushed out = it reads a 1.
 *   REQ  (set 8)   : we PRIME+PROBE it; when it turns slow, the receiver evicted
 *                    it = "go" -> encode this byte now.
 *   ACK  (set 9)   : we EVICT it to tell the receiver "done, read the data".
 *
 * Start the RECEIVER first, then this sender. Reserve huge pages first
 * (each process needs EV_PAGES=2; reserve >= 8):
 *   sudo sh -c 'sync; echo 3 > /proc/sys/vm/drop_caches; echo 1 > /proc/sys/vm/compact_memory; echo 16 > /proc/sys/vm/nr_hugepages'
 *   gcc -O2 xcore_pp_sender.c -o xcore_pp_sender
 *   ./xcore_pp_sender
 */
#include "pp_common.h"

int main(void){
    pin(CORE_TX);
    if(pp_init()) return 1;

    /* local threshold: detect when the receiver has evicted our REQ prime lines.
     * Calibrate on the NEUTRAL set, NOT on REQ itself: by the time the sender
     * starts, the receiver is already strobing REQ, which would corrupt a REQ
     * self-calibration. The neutral set is never strobed, so it stays clean. */
    uint64_t thr_req = self_calibrate(SET_CAL);
    printf("[TX] ready on core %d. (Start AFTER the receiver.)\n", CORE_TX); fflush(stdout);

    srand(SEED);
    for(int r=0; r<WARMUP+NBYTES; r++){
        /* identical PRNG/known-byte stream as the receiver (same SEED) */
        uint8_t byte = (r<WARMUP) ? ((r&1)?0xFF:0x00) : (uint8_t)(rand()&0xFF);

        /* 4-PHASE INTERLOCKED HANDSHAKE (matches the receiver).
         * Phase 1: arm REQ sensing, then WAIT for the receiver to ASSERT "go"
         * (our primed REQ lines turn slow because the receiver evicts them). */
        prime_set(SET_REQ);
        unsigned guard=0;
        while(probe_set(SET_REQ) < thr_req && ++guard < SPIN_GUARD) { /* spin */ }

        /* ENCODE: for every 1-bit, evict that data set, BEFORE asserting done.
         * The receiver primed those sets; our eviction pushes its lines out.    */
        for(int b=0;b<NBITS;b++) if(byte & (1u<<b)) evict_set(b);

        /* Phase 2: ASSERT "done" (evict ACK) and HOLD it until the receiver
         * DEASSERTS "go" (REQ returns fast = receiver stopped evicting it and our
         * probe re-primed it). Holding ACK until then is the interlock that stops
         * the two sides from slipping out of step. */
        guard=0;
        do {
            evict_set(SET_ACK);                 /* assert "done"                  */
        } while(probe_set(SET_REQ) >= thr_req && ++guard < SPIN_GUARD);
    }
    printf("[TX] sent %d bytes (%d warmup + %d scored).\n", WARMUP+NBYTES, WARMUP, NBYTES);
    return 0;
}
