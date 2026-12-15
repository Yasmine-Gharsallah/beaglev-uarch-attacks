/* xcore_pp_receiver.c — RECEIVER, cross-core covert channel, Prime+Probe.
 *
 * A fully INDEPENDENT program (no fork, no shared memory with the sender). It
 * recovers a byte stream from the sender purely through L2 cache contention,
 * and synchronizes with the sender through the cache itself (REQ/ACK strobe
 * sets) — no shared variable, pipe, or socket.
 *
 * Roles of the three cache-set channels (receiver's side):
 *   data sets 0..7 : PRIME them, then (after the sender encodes) PROBE them.
 *                    slow probe = our lines were evicted = sender sent a 1.
 *   REQ  (set 8)   : we EVICT it to tell the sender "go, encode now".
 *   ACK  (set 9)   : we PRIME+PROBE it; when it turns slow, the sender evicted
 *                    it = "done" -> we may read the data.
 *
 * Run the SENDER and this receiver as two separate processes (two terminals).
 * Reserve huge pages first (each process needs EV_PAGES=2; reserve >= 8):
 *   sudo sh -c 'sync; echo 3 > /proc/sys/vm/drop_caches; echo 1 > /proc/sys/vm/compact_memory; echo 16 > /proc/sys/vm/nr_hugepages'
 *   gcc -O2 xcore_pp_receiver.c -o xcore_pp_receiver
 *   ./xcore_pp_receiver          # start this first, then the sender
 */
#include "pp_common.h"

int main(void){
    pin(CORE_RX);
    if(pp_init()) return 1;

    /* local threshold for detecting an evicted (slow) probe — no comms needed.
     * Calibrate on the NEUTRAL set (nobody strobes it) so the measurement can't
     * be corrupted by the sender's activity; all sets are geometrically the same
     * so one threshold serves the data sets and the ACK strobe alike. */
    uint64_t thr = self_calibrate(SET_CAL);
    uint64_t thr_data = thr, thr_ack = thr;
    printf("[RX] ready on core %d. Start the sender now.\n", CORE_RX); fflush(stdout);

    srand(SEED);
    int bit_err=0, byte_err=0, desync=0;
    long bits=(long)NBYTES*NBITS;
    struct timespec t0,t1; int timing=0;

    for(int r=0; r<WARMUP+NBYTES; r++){
        /* PRIME the 8 data sets, and arm ACK sensing (prime it too) */
        for(int b=0;b<NBITS;b++) prime_set(b);
        prime_set(SET_ACK);

        /* 4-PHASE INTERLOCKED HANDSHAKE (prevents the two sides from slipping).
         * Phase 1: ASSERT "go" (evict REQ) and keep asserting until the sender
         * ASSERTS "done" (ACK turns slow = sender evicted it). */
        unsigned guard=0; int lost=0;
        do {
            evict_set(SET_REQ);                 /* assert "go"                    */
        } while(probe_set(SET_ACK) < thr_ack && ++guard < SPIN_GUARD);
        if(guard>=SPIN_GUARD) lost=1;

        /* DECODE: the sender encoded the data sets BEFORE asserting ACK, so the
         * data is stable now. Slow probe => our lines were evicted => bit = 1.  */
        uint8_t recv=0;
        for(int b=0;b<NBITS;b++) if(probe_set(b) >= thr_data) recv |= (1u<<b);

        /* Phase 2: DEASSERT "go" (simply stop evicting REQ) and WAIT for the
         * sender to DEASSERT "done" (ACK returns fast, because once the sender
         * sees "go" clear it stops evicting ACK and our probe re-primes it).
         * This completes the interlock so the next round starts aligned. */
        guard=0;
        while(probe_set(SET_ACK) >= thr_ack && ++guard < SPIN_GUARD) { }
        if(guard>=SPIN_GUARD) lost=1;
        if(lost) desync++;                      /* lost the sender this round     */

        /* ground truth: identical PRNG stream as the sender (same SEED).
         * WARMUP rounds send a known pattern and are not scored (let sync lock). */
        uint8_t truth = (r<WARMUP) ? ((r&1)?0xFF:0x00) : (uint8_t)(rand()&0xFF);

        if(r==WARMUP){ clock_gettime(CLOCK_MONOTONIC,&t0); timing=1; }
        if(r>=WARMUP){
            uint8_t diff = truth ^ recv;
            if(diff){ byte_err++; for(int b=0;b<NBITS;b++) if(diff&(1u<<b)) bit_err++; }
            if(r<WARMUP+5) printf("byte %d: sent 0x%02X recv 0x%02X %s\n",
                r-WARMUP, truth, recv, diff?"MISMATCH":"ok");
        }
    }
    if(timing) clock_gettime(CLOCK_MONOTONIC,&t1);
    double secs = timing ? (t1.tv_sec-t0.tv_sec)+(t1.tv_nsec-t0.tv_nsec)/1e9 : 0;

    printf("\n%d bytes, TWO INDEPENDENT PROCESSES, NO SHARED MEMORY, cache-synchronized\n", NBYTES);
    printf("(rx=core %d, tx=core %d, cross-core Prime+Probe over shared L2)\n", CORE_RX, CORE_TX);
    printf("byte accuracy: %.2f%%  (%d wrong)\n", 100.0*(NBYTES-byte_err)/NBYTES, byte_err);
    printf("bit  accuracy: %.3f%%  (%d/%ld bits)\n", 100.0*(bits-bit_err)/bits, bit_err, bits);
    if(secs>0) printf("time: %.3f s  throughput: %.0f bits/s\n", secs, bits/secs);
    if(desync) printf("WARNING: %d rounds hit the sync timeout (sender lost) — likely desync\n", desync);
    return 0;
}
