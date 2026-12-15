/* =============================================================================
 * xcore_pp_clk_receiver.c  —  the RECEIVER (core 0), clocked, no shared memory
 * =============================================================================
 * BEGINNER-ANNOTATED COPY of src/xcore_pp_clk_receiver.c.
 *
 * It recovers the byte stream the sender transmits, using ONLY cache timing,
 * with NO shared memory and NO handshake. Each frame it PRIMES set 0 in the
 * quiet, waits while the sender (maybe) hammers it, then PROBES: a slow probe
 * means the sender hammered the set -> bit 1. Each bit is read REPEAT times and
 * majority-voted. Timing is driven by the shared CLOCK_MONOTONIC.
 *
 * Start THIS first (or together with the sender), within a few seconds.
 *   gcc -O2 xcore_pp_clk_receiver.c -o xcore_pp_clk_receiver && ./xcore_pp_clk_receiver
 * ---------------------------------------------------------------------------*/
#include "pp_common.h"

int main(void){
    pin(CORE_RX);                          /* lock to core 0                    */
    if(pp_init()) return 1;                /* our own private huge pages        */
    uint64_t thr = self_calibrate(SET_CAL);/* local fast/slow threshold (~1680) */
    srand(SEED);                           /* same stream as sender -> truth    */

    uint64_t start = rendezvous_ns();      /* SAME value the sender computes     */
    printf("[RX] core %d, sampling at rendezvous in %.1f s (thresh=%llu). Start the sender now.\n",
        CORE_RX, (double)(start-now_ns())/1e9, (unsigned long long)thr); fflush(stdout);

    int bit_err=0, byte_err=0; long bits=(long)NBYTES*NBITS;   /* error counters */
    struct timespec t0,t1; int timing=0;

    for(int r=0; r<WARMUP+NBYTES; r++){
        uint8_t recv=0;
        /* SERIAL, ONE SET: read the 8 bits one per frame on set 0. Each bit is
         * majority-voted over REPEAT frames. Only one set is active -> no
         * inter-bit interference, so the residual errors are RANDOM and voting
         * actually fixes them.                                                 */
        for(int bit=0; bit<NBITS; bit++){
            int vote=0;
            for(int rep=0; rep<REPEAT; rep++){
                /* same global frame number as the sender -> same instant */
                uint64_t fidx = (((uint64_t)r*NBITS + bit)*REPEAT) + rep;
                uint64_t fs   = start + fidx*FRAME_NS;

                busy_until(fs + (FRAME_NS*2)/10);  /* 20%: PRIME in the QUIET,   */
                prime_set(0);                      /*      before the sender hammers */
                busy_until(fs + (FRAME_NS*7)/10);  /* 70%: PROBE, after the hammer   */
                if(probe_set(0) >= thr) vote++;    /* slow => this copy reads "1"    */
            }
            if(vote*2 > REPEAT) recv |= (1u<<bit); /* majority of 3 -> the bit value */
        }

        /* ground truth: regenerate the sender's byte from the shared PRNG */
        uint8_t truth = (r<WARMUP) ? ((r&1)?0xFF:0x00) : (uint8_t)(rand()&0xFF);
        if(r==WARMUP){ clock_gettime(CLOCK_MONOTONIC,&t0); timing=1; }  /* start timer */
        if(r>=WARMUP){                                 /* score only real data */
            uint8_t diff = truth ^ recv;               /* 1 bit per disagreement */
            if(diff){ byte_err++; for(int b=0;b<NBITS;b++) if(diff&(1u<<b)) bit_err++; }
            if(r<WARMUP+5) printf("byte %d: sent 0x%02X recv 0x%02X %s\n",
                r-WARMUP, truth, recv, diff?"MISMATCH":"ok");
        }
    }
    if(timing) clock_gettime(CLOCK_MONOTONIC,&t1);
    double secs = timing ? (t1.tv_sec-t0.tv_sec)+(t1.tv_nsec-t0.tv_nsec)/1e9 : 0;

    printf("\n%d bytes, TWO INDEPENDENT PROCESSES, NO SHARED MEMORY, CLOCK-synchronized\n", NBYTES);
    printf("(rx=core %d, tx=core %d, cross-core Prime+Probe over shared L2)\n", CORE_RX, CORE_TX);
    printf("byte accuracy: %.2f%%  (%d wrong)\n", 100.0*(NBYTES-byte_err)/NBYTES, byte_err);
    printf("bit  accuracy: %.3f%%  (%d/%ld bits)\n", 100.0*(bits-bit_err)/bits, bit_err, bits);
    if(secs>0) printf("time: %.3f s  throughput: %.0f bits/s\n", secs, bits/secs);
    return 0;
}
