/* =============================================================================
 * xcore_pp_clk_sender.c  —  the SENDER (core 1), clocked, no shared memory
 * =============================================================================
 * BEGINNER-ANNOTATED COPY of src/xcore_pp_clk_sender.c.
 *
 * It transmits a byte stream to the receiver using ONLY cache contention, with
 * NO shared memory and NO handshake. It encodes a 1-bit by HAMMERING (repeatedly
 * evicting) cache set 0 during the bit's time-frame; a 0-bit it just stays
 * silent. Timing is driven by the shared CLOCK_MONOTONIC, so sender and receiver
 * agree on frame boundaries without ever talking.
 *
 * Start the RECEIVER and this sender together (within a few seconds). Reserve
 * huge pages first (>=8):
 *   sudo sh -c 'sync; echo 3 > /proc/sys/vm/drop_caches; echo 1 > /proc/sys/vm/compact_memory; echo 16 > /proc/sys/vm/nr_hugepages'
 *   gcc -O2 xcore_pp_clk_sender.c -o xcore_pp_clk_sender && ./xcore_pp_clk_sender
 * ---------------------------------------------------------------------------*/
#include "pp_common.h"       /* the engine: pp_init, evict_set, clock helpers... */

int main(void){
    pin(CORE_TX);            /* lock to core 1                                   */
    if(pp_init()) return 1;  /* allocate OUR OWN private huge pages + line sets  */
    srand(SEED);             /* same seed as the receiver -> same byte stream    */

    /* Compute the shared rendezvous time. The receiver computes the SAME value
     * (both round "now" up to the next 5 s boundary), so they start together. */
    uint64_t start = rendezvous_ns();
    fprintf(stderr,"[TX] core %d, transmitting at rendezvous in %.1f s. Frame=%llu us.\n",
        CORE_TX, (double)(start-now_ns())/1e9, (unsigned long long)(FRAME_NS/1000));

    /* loop over WARMUP settle bytes then NBYTES real bytes */
    for(int r=0; r<WARMUP+NBYTES; r++){
        /* the byte to send: a known pattern during warmup, else random. The
         * receiver regenerates the SAME value (same seed) to score accuracy. */
        uint8_t byte = (r<WARMUP) ? ((r&1)?0xFF:0x00) : (uint8_t)(rand()&0xFF);

        /* SERIAL, ONE SET: send the 8 bits one per frame, always on set 0.
         * Only one set is ever active, so the bits can't interfere with each
         * other (the 8-parallel version did, via the L2 banks). Each bit is
         * sent REPEAT (=3) times so the receiver can majority-vote.           */
        for(int bit=0; bit<NBITS; bit++){
            int one = (byte >> bit) & 1;             /* is this bit a 1?         */
            for(int rep=0; rep<REPEAT; rep++){
                /* GLOBAL frame number, computed the SAME way on both sides, so
                 * frame fidx happens at the same instant for sender & receiver. */
                uint64_t fidx = (((uint64_t)r*NBITS + bit)*REPEAT) + rep;
                uint64_t fs   = start + fidx*FRAME_NS;   /* this frame's start time */

                busy_until(fs + (FRAME_NS*3)/10);        /* wait until 30% of frame */
                uint64_t hammer_end = fs + (FRAME_NS*6)/10;  /* hammer until 60%    */
                /* For a 1-bit: CONTINUOUSLY evict set 0 for [30%,60%] (the
                 * continuous-hammer regime measured at ~98% detection). For a
                 * 0-bit: do nothing -> the receiver's primes stay resident.   */
                if(one) while(now_ns() < hammer_end) evict_set(0);
            }
        }
    }
    printf("[TX] done: %d bytes (%d warmup + %d data) at %llu us/byte.\n",
        WARMUP+NBYTES, WARMUP, NBYTES, (unsigned long long)(FRAME_NS/1000));
    return 0;
}
