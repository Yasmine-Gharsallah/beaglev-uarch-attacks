/* xcore_pp_clk_sender.c — SENDER, cross-core covert channel, Prime+Probe,
 * CLOCKED synchronization (no fork, no shared memory, no shared-memory handshake).
 *
 * Synchronization rides on the system-wide CLOCK_MONOTONIC: both processes derive
 * the SAME per-byte time schedule from the shared clock, so they stay aligned with
 * no handshake. Each byte gets a FRAME_NS window; inside its window this sender
 * CONTINUOUSLY HAMMERS (evicts) the data sets for the 1-bits — the exact
 * continuous-eviction regime measured at ~98% cross-core detection (pp_diag).
 *
 * Start the RECEIVER first, then this sender, within a few seconds (same ALIGN
 * window). Reserve huge pages first (>=8):
 *   sudo sh -c 'sync; echo 3 > /proc/sys/vm/drop_caches; echo 1 > /proc/sys/vm/compact_memory; echo 16 > /proc/sys/vm/nr_hugepages'
 *   gcc -O2 xcore_pp_clk_sender.c -o xcore_pp_clk_sender && ./xcore_pp_clk_sender
 */
#include "pp_common.h"

int main(void){
    pin(CORE_TX);
    if(pp_init()) return 1;
    srand(SEED);

    uint64_t start = rendezvous_ns();      /* same value as the receiver          */
    fprintf(stderr,"[TX] core %d, transmitting at rendezvous in %.1f s. Frame=%llu us.\n",
        CORE_TX, (double)(start-now_ns())/1e9, (unsigned long long)(FRAME_NS/1000));

    for(int r=0; r<WARMUP+NBYTES; r++){
        uint8_t byte = (r<WARMUP) ? ((r&1)?0xFF:0x00) : (uint8_t)(rand()&0xFF);

        /* SERIAL, ONE SET: send the 8 bits one per frame, always using set 0 (the
         * single set the diagnostic proved at ~98%). Only one set is ever active,
         * so the 8 bits can't interfere with each other. Each bit is sent REPEAT
         * times for the receiver's majority vote. */
        for(int bit=0; bit<NBITS; bit++){
            int one = (byte >> bit) & 1;
            for(int rep=0; rep<REPEAT; rep++){
                uint64_t fidx = (((uint64_t)r*NBITS + bit)*REPEAT) + rep;
                uint64_t fs = start + fidx*FRAME_NS;
                busy_until(fs + (FRAME_NS*3)/10);          /* hammer [30%,60%]     */
                uint64_t hammer_end = fs + (FRAME_NS*6)/10;
                if(one) while(now_ns() < hammer_end) evict_set(0);
            }
        }
    }
    printf("[TX] done: %d bytes (%d warmup + %d data) at %llu us/byte.\n",
        WARMUP+NBYTES, WARMUP, NBYTES, (unsigned long long)(FRAME_NS/1000));
    return 0;
}
