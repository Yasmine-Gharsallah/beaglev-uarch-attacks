/* xcore_pp_clk_receiver.c — RECEIVER, cross-core covert channel, Prime+Probe,
 * CLOCKED synchronization (no fork, no shared memory, no shared-memory handshake).
 *
 * Both processes derive the SAME per-byte schedule from the system-wide
 * CLOCK_MONOTONIC, so no handshake is needed. Each frame: PRIME all data sets at
 * the start, then PROBE them near the end (after the sender has hammered the
 * 1-bit sets in the middle). slow probe = our lines evicted = bit 1.
 *
 * Start THIS first, then the sender, within a few seconds. Reserve huge pages (>=8).
 *   gcc -O2 xcore_pp_clk_receiver.c -o xcore_pp_clk_receiver && ./xcore_pp_clk_receiver
 */
#include "pp_common.h"

int main(void){
    pin(CORE_RX);
    if(pp_init()) return 1;
    uint64_t thr = self_calibrate(SET_CAL);
    srand(SEED);

    uint64_t start = rendezvous_ns();      /* same value as the sender            */
    printf("[RX] core %d, sampling at rendezvous in %.1f s (thresh=%llu). Start the sender now.\n",
        CORE_RX, (double)(start-now_ns())/1e9, (unsigned long long)thr); fflush(stdout);

    int bit_err=0, byte_err=0; long bits=(long)NBYTES*NBITS;
    struct timespec t0,t1; int timing=0;

    for(int r=0; r<WARMUP+NBYTES; r++){
        /* SERIAL, ONE SET: read the 8 bits one per frame on set 0, each bit
         * majority-voted over REPEAT frames. Only one set active -> no inter-bit
         * interference, so voting now fixes the (random) residual errors. */
        uint8_t recv=0;
        for(int bit=0; bit<NBITS; bit++){
            int vote=0;
            for(int rep=0; rep<REPEAT; rep++){
                uint64_t fidx = (((uint64_t)r*NBITS + bit)*REPEAT) + rep;
                uint64_t fs = start + fidx*FRAME_NS;
                busy_until(fs + (FRAME_NS*2)/10);          /* 20%: prime (quiet)   */
                prime_set(0);
                busy_until(fs + (FRAME_NS*7)/10);          /* 70%: probe           */
                if(probe_set(0) >= thr) vote++;
            }
            if(vote*2 > REPEAT) recv |= (1u<<bit);         /* majority -> bit value */
        }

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

    printf("\n%d bytes, TWO INDEPENDENT PROCESSES, NO SHARED MEMORY, CLOCK-synchronized\n", NBYTES);
    printf("(rx=core %d, tx=core %d, cross-core Prime+Probe over shared L2)\n", CORE_RX, CORE_TX);
    printf("byte accuracy: %.2f%%  (%d wrong)\n", 100.0*(NBYTES-byte_err)/NBYTES, byte_err);
    printf("bit  accuracy: %.3f%%  (%d/%ld bits)\n", 100.0*(bits-bit_err)/bits, bit_err, bits);
    if(secs>0) printf("time: %.3f s  throughput: %.0f bits/s\n", secs, bits/secs);
    return 0;
}
